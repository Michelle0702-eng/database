#include <algorithm>
#include <string>
#include <thread>  // NOLINT
#include <utility>

#include "common/exception.h"
#include "common/logger.h"
#include "common/rid.h"
#include "storage/index/b_plus_tree.h"
#include "storage/page/header_page.h"

namespace bustub {
INDEX_TEMPLATE_ARGUMENTS
BPLUSTREE_TYPE::BPlusTree(std::string name, BufferPoolManager *buffer_pool_manager, const KeyComparator &comparator,
                          int leaf_max_size, int internal_max_size)
    : index_name_(std::move(name)),
      root_page_id_(INVALID_PAGE_ID),
      buffer_pool_manager_(buffer_pool_manager),
      comparator_(comparator),
      leaf_max_size_(leaf_max_size),
      internal_max_size_(internal_max_size) {
  if (leaf_max_size < 2 || leaf_max_size > static_cast<int>(LEAF_PAGE_SIZE) || internal_max_size < 3 ||
      internal_max_size > static_cast<int>(INTERNAL_PAGE_SIZE)) {
    throw std::invalid_argument("Invalid B+ tree page capacity");
  }
}

/*
 * Helper function to decide whether current b+tree is empty
 */
INDEX_TEMPLATE_ARGUMENTS
auto BPLUSTREE_TYPE::IsEmpty() const -> bool {
  std::scoped_lock<std::mutex> lock(root_latch_);
  return root_page_id_ == INVALID_PAGE_ID;
}
/*****************************************************************************
 * SEARCH
 *****************************************************************************/
/*
 * Return the only value that associated with input key
 * This method is used for point query
 * @return : true means key exists
 */
INDEX_TEMPLATE_ARGUMENTS
auto BPLUSTREE_TYPE::GetValue(const KeyType &key, std::vector<ValueType> *result, Transaction *transaction) -> bool {
  auto *page = FindReadLeaf(key);
  if (page == nullptr) {
    return false;
  }
  auto *leaf = reinterpret_cast<LeafPage *>(page->GetData());
  const int index = leaf->KeyIndex(key, comparator_);
  const bool found = index < leaf->GetSize() && comparator_(leaf->KeyAt(index), key) == 0;
  if (found) {
    result->push_back(leaf->GetItem(index).second);
  }
  page->RUnlatch();
  buffer_pool_manager_->UnpinPage(page->GetPageId(), false);
  return found;
}

/*****************************************************************************
 * INSERTION
 *****************************************************************************/
/*
 * Insert constant key & value pair into b+ tree
 * if current tree is empty, start new tree, update root page id and insert
 * entry, otherwise insert into leaf page.
 * @return: since we only support unique key, if user try to insert duplicate
 * keys return false, otherwise return true.
 */
INDEX_TEMPLATE_ARGUMENTS
auto BPLUSTREE_TYPE::Insert(const KeyType &key, const ValueType &value, Transaction *transaction) -> bool {
  for (;;) {
    try {
      WriteContext context(this, transaction);
      if (root_page_id_ == INVALID_PAGE_ID) {
        auto *page = NewWritePage(&context);
        auto *leaf = reinterpret_cast<LeafPage *>(page->GetData());
        leaf->Init(page->GetPageId(), INVALID_PAGE_ID, leaf_max_size_);
        leaf->InsertAt(0, key, value);
        root_page_id_ = page->GetPageId();
        UpdateRootPageId(1);
        context.committed_ = true;
        return true;
      }
      auto *page = FindWriteLeaf(key, &context, true);
      auto *leaf = reinterpret_cast<LeafPage *>(page->GetData());
      const int index = leaf->KeyIndex(key, comparator_);
      if (index < leaf->GetSize() && comparator_(leaf->KeyAt(index), key) == 0) {
        return false;
      }

      // Reserve all split pages before changing the tree. Under buffer pressure,
      // a failed reservation can release its path and retry without losing data.
      std::vector<Page *> reserved;
      if (leaf->GetSize() + 1 == leaf->GetMaxSize()) {
        int count = 1;
        auto *node = static_cast<BPlusTreePage *>(leaf);
        while (true) {
          if (node->IsRootPage()) {
            count++;
            break;
          }
          auto *parent_page = GetHeldPage(context.transaction_, node->GetParentPageId());
          assert(parent_page != nullptr);
          node = reinterpret_cast<BPlusTreePage *>(parent_page->GetData());
          if (node->GetSize() < node->GetMaxSize()) {
            break;
          }
          count++;
        }
        for (int i = 0; i < count; i++) {
          reserved.push_back(NewWritePage(&context));
        }
      }
      leaf->InsertAt(index, key, value);
      if (leaf->GetSize() == leaf->GetMaxSize()) {
        auto *right_page = reserved.front();
        auto *right = reinterpret_cast<LeafPage *>(right_page->GetData());
        right->Init(right_page->GetPageId(), leaf->GetParentPageId(), leaf_max_size_);
        const int middle = leaf->GetSize() / 2;
        for (int i = middle; i < leaf->GetSize(); i++) {
          const auto &item = leaf->GetItem(i);
          right->InsertAt(right->GetSize(), item.first, item.second);
        }
        leaf->SetSize(middle);
        right->SetNextPageId(leaf->GetNextPageId());
        leaf->SetNextPageId(right->GetPageId());
        InsertIntoParent(page, right->KeyAt(0), right_page, &context, reserved);
      }
      context.committed_ = true;
      return true;
    } catch (const BufferPoolFull &) {
      std::this_thread::yield();
    }
  }
}

/*****************************************************************************
 * REMOVE
 *****************************************************************************/
/*
 * Delete key & value pair associated with input key
 * If current tree is empty, return immediately.
 * If not, User needs to first find the right leaf page as deletion target, then
 * delete entry from leaf page. Remember to deal with redistribute or merge if
 * necessary.
 */
INDEX_TEMPLATE_ARGUMENTS
void BPLUSTREE_TYPE::Remove(const KeyType &key, Transaction *transaction) {
  for (;;) {
    try {
      WriteContext context(this, transaction);
      if (root_page_id_ == INVALID_PAGE_ID) {
        return;
      }
      auto *page = FindWriteLeaf(key, &context, false);
      auto *leaf = reinterpret_cast<LeafPage *>(page->GetData());
      const int index = leaf->KeyIndex(key, comparator_);
      if (index == leaf->GetSize() || comparator_(leaf->KeyAt(index), key) != 0) {
        return;
      }
      leaf->RemoveAt(index);
      Rebalance(page, &context);
      context.committed_ = true;
      return;
    } catch (const BufferPoolFull &) {
      std::this_thread::yield();
    }
  }
}

/*****************************************************************************
 * INDEX ITERATOR
 *****************************************************************************/
/*
 * Input parameter is void, find the leftmost leaf page first, then construct
 * index iterator
 * @return : index iterator
 */
INDEX_TEMPLATE_ARGUMENTS
auto BPLUSTREE_TYPE::Begin() -> INDEXITERATOR_TYPE {
  auto *page = FindReadLeaf(KeyType{}, true);
  return page == nullptr ? End() : INDEXITERATOR_TYPE(buffer_pool_manager_, page, 0);
}

/*
 * Input parameter is low key, find the leaf page that contains the input key
 * first, then construct index iterator
 * @return : index iterator
 */
INDEX_TEMPLATE_ARGUMENTS
auto BPLUSTREE_TYPE::Begin(const KeyType &key) -> INDEXITERATOR_TYPE {
  auto *page = FindReadLeaf(key);
  if (page == nullptr) {
    return End();
  }
  const int index = reinterpret_cast<LeafPage *>(page->GetData())->KeyIndex(key, comparator_);
  return INDEXITERATOR_TYPE(buffer_pool_manager_, page, index);
}

/*
 * Input parameter is void, construct an index iterator representing the end
 * of the key/value pair in the leaf node
 * @return : index iterator
 */
INDEX_TEMPLATE_ARGUMENTS
auto BPLUSTREE_TYPE::End() -> INDEXITERATOR_TYPE { return INDEXITERATOR_TYPE(); }

/**
 * @return Page id of the root of this tree
 */
INDEX_TEMPLATE_ARGUMENTS
auto BPLUSTREE_TYPE::GetRootPageId() -> page_id_t {
  std::scoped_lock<std::mutex> lock(root_latch_);
  return root_page_id_;
}

INDEX_TEMPLATE_ARGUMENTS
BPLUSTREE_TYPE::WriteContext::WriteContext(BPlusTree *tree, Transaction *transaction)
    : local_transaction_(transaction == nullptr ? std::make_unique<Transaction>(0) : nullptr),
      transaction_(transaction == nullptr ? local_transaction_.get() : transaction),
      tree_(tree),
      root_lock_(tree->root_latch_) {
  assert(transaction_->GetPageSet()->empty());
}

INDEX_TEMPLATE_ARGUMENTS
BPLUSTREE_TYPE::WriteContext::~WriteContext() {
  if (!committed_) {
    for (auto *page : new_pages_) {
      reinterpret_cast<BPlusTreePage *>(page->GetData())->SetPageType(IndexPageType::INVALID_INDEX_PAGE);
    }
  }
  tree_->ReleasePages(transaction_);
}

INDEX_TEMPLATE_ARGUMENTS
auto BPLUSTREE_TYPE::GetHeldPage(Transaction *transaction, page_id_t page_id) const -> Page * {
  for (auto *page : *transaction->GetPageSet()) {
    if (page->GetPageId() == page_id) {
      return page;
    }
  }
  return nullptr;
}

INDEX_TEMPLATE_ARGUMENTS
auto BPLUSTREE_TYPE::FetchWritePage(page_id_t page_id, Transaction *transaction, bool wait) -> Page * {
  if (auto *held = GetHeldPage(transaction, page_id); held != nullptr) {
    return held;
  }
  auto *page = buffer_pool_manager_->FetchPage(page_id);
  while (page == nullptr) {
    if (!wait) {
      throw BufferPoolFull{};
    }
    std::this_thread::yield();
    page = buffer_pool_manager_->FetchPage(page_id);
  }
  page->WLatch();
  transaction->AddIntoPageSet(page);
  return page;
}

INDEX_TEMPLATE_ARGUMENTS
auto BPLUSTREE_TYPE::NewWritePage(WriteContext *context) -> Page * {
  page_id_t page_id;
  auto *page = buffer_pool_manager_->NewPage(&page_id);
  if (page == nullptr) {
    throw BufferPoolFull{};
  }
  page->WLatch();
  context->transaction_->AddIntoPageSet(page);
  context->new_pages_.push_back(page);
  return page;
}

INDEX_TEMPLATE_ARGUMENTS
void BPLUSTREE_TYPE::ReleasePage(Page *page, Transaction *transaction) {
  auto pages = transaction->GetPageSet();
  auto it = std::find(pages->begin(), pages->end(), page);
  assert(it != pages->end());
  pages->erase(it);
  const auto page_id = page->GetPageId();
  if (reinterpret_cast<BPlusTreePage *>(page->GetData())->IsRetired()) {
    transaction->AddIntoDeletedPageSet(page_id);
  }
  page->WUnlatch();
  buffer_pool_manager_->UnpinPage(page_id, true);
}

INDEX_TEMPLATE_ARGUMENTS
void BPLUSTREE_TYPE::ReleasePages(Transaction *transaction) {
  auto pages = transaction->GetPageSet();
  while (!pages->empty()) {
    ReleasePage(pages->front(), transaction);
  }
  auto deleted = transaction->GetDeletedPageSet();
  for (auto it = deleted->begin(); it != deleted->end();) {
    if (buffer_pool_manager_->DeletePage(*it)) {
      it = deleted->erase(it);
    } else {
      ++it;
    }
  }
}

INDEX_TEMPLATE_ARGUMENTS
auto BPLUSTREE_TYPE::IsSafe(BPlusTreePage *node, bool insert) const -> bool {
  if (insert) {
    return node->GetSize() < node->GetMaxSize() - (node->IsLeafPage() ? 1 : 0);
  }
  return node->GetSize() > node->GetMinSize();
}

INDEX_TEMPLATE_ARGUMENTS
auto BPLUSTREE_TYPE::FindWriteLeaf(const KeyType &key, WriteContext *context, bool insert) -> Page * {
  auto *page = FetchWritePage(root_page_id_, context->transaction_);
  auto *node = reinterpret_cast<BPlusTreePage *>(page->GetData());
  if (IsSafe(node, insert)) {
    context->root_lock_.unlock();
  }
  while (!node->IsLeafPage()) {
    auto *internal = reinterpret_cast<InternalPage *>(node);
    // Acquire the child latch before releasing any ancestor latch.
    auto *child_page = buffer_pool_manager_->FetchPage(internal->Lookup(key, comparator_));
    if (child_page == nullptr) {
      throw BufferPoolFull{};
    }
    child_page->WLatch();
    auto *child = reinterpret_cast<BPlusTreePage *>(child_page->GetData());
    if (IsSafe(child, insert)) {
      ReleasePages(context->transaction_);
      if (context->root_lock_.owns_lock()) {
        context->root_lock_.unlock();
      }
    }
    context->transaction_->AddIntoPageSet(child_page);
    page = child_page;
    node = child;
  }
  return page;
}

INDEX_TEMPLATE_ARGUMENTS
auto BPLUSTREE_TYPE::FindReadLeaf(const KeyType &key, bool leftmost) -> Page * {
  for (;;) {
    std::unique_lock<std::mutex> lock(root_latch_);
    if (root_page_id_ == INVALID_PAGE_ID) {
      return nullptr;
    }
    auto *page = buffer_pool_manager_->FetchPage(root_page_id_);
    if (page == nullptr) {
      lock.unlock();
      std::this_thread::yield();
      continue;
    }
    page->RLatch();
    lock.unlock();
    while (!reinterpret_cast<BPlusTreePage *>(page->GetData())->IsLeafPage()) {
      auto *internal = reinterpret_cast<InternalPage *>(page->GetData());
      const auto child_id = leftmost ? internal->ValueAt(0) : internal->Lookup(key, comparator_);
      auto *child = buffer_pool_manager_->FetchPage(child_id);
      if (child != nullptr) {
        child->RLatch();
      }
      page->RUnlatch();
      buffer_pool_manager_->UnpinPage(page->GetPageId(), false);
      page = child;
      if (page == nullptr) {
        break;
      }
    }
    if (page != nullptr) {
      return page;
    }
    std::this_thread::yield();
  }
}

INDEX_TEMPLATE_ARGUMENTS
void BPLUSTREE_TYPE::SetParent(page_id_t child_id, page_id_t parent_id, WriteContext *context) {
  auto *page = GetHeldPage(context->transaction_, child_id);
  const bool already_held = page != nullptr;
  if (!already_held) {
    page = FetchWritePage(child_id, context->transaction_, true);
  }
  reinterpret_cast<BPlusTreePage *>(page->GetData())->SetParentPageId(parent_id);
  if (!already_held) {
    ReleasePage(page, context->transaction_);
  }
}

INDEX_TEMPLATE_ARGUMENTS
void BPLUSTREE_TYPE::InsertIntoParent(Page *left_page, KeyType key, Page *right_page, WriteContext *context,
                                      const std::vector<Page *> &reserved) {
  size_t next_reserved = 1;
  while (true) {
    auto *left = reinterpret_cast<BPlusTreePage *>(left_page->GetData());
    auto *right = reinterpret_cast<BPlusTreePage *>(right_page->GetData());
    if (left->IsRootPage()) {
      auto *root_page = reserved.at(next_reserved++);
      auto *root = reinterpret_cast<InternalPage *>(root_page->GetData());
      root->Init(root_page->GetPageId(), INVALID_PAGE_ID, internal_max_size_);
      root->InsertAt(0, KeyType{}, left->GetPageId());
      root->InsertAt(1, key, right->GetPageId());
      left->SetParentPageId(root->GetPageId());
      right->SetParentPageId(root->GetPageId());
      root_page_id_ = root->GetPageId();
      UpdateRootPageId();
      return;
    }
    auto *parent_page = GetHeldPage(context->transaction_, left->GetParentPageId());
    assert(parent_page != nullptr);
    auto *parent = reinterpret_cast<InternalPage *>(parent_page->GetData());
    const int index = parent->ValueIndex(left->GetPageId()) + 1;
    assert(index > 0);
    if (parent->GetSize() < parent->GetMaxSize()) {
      parent->InsertAt(index, key, right->GetPageId());
      right->SetParentPageId(parent->GetPageId());
      return;
    }

    // Keep the overflow entry in temporary storage, never beyond the 4KB page.
    std::vector<std::pair<KeyType, page_id_t>> entries;
    entries.reserve(parent->GetSize() + 1);
    for (int i = 0; i < parent->GetSize(); i++) {
      entries.push_back(parent->GetItem(i));
    }
    entries.insert(entries.begin() + index, {key, right->GetPageId()});
    auto *new_page = reserved.at(next_reserved++);
    auto *new_internal = reinterpret_cast<InternalPage *>(new_page->GetData());
    new_internal->Init(new_page->GetPageId(), parent->GetParentPageId(), internal_max_size_);
    const int middle = static_cast<int>(entries.size()) / 2;
    key = entries[middle].first;
    parent->SetSize(0);
    for (int i = 0; i < middle; i++) {
      parent->InsertAt(parent->GetSize(), entries[i].first, entries[i].second);
    }
    for (size_t i = middle; i < entries.size(); i++) {
      new_internal->InsertAt(new_internal->GetSize(), entries[i].first, entries[i].second);
    }
    new_internal->SetKeyAt(0, KeyType{});
    // The completed child split no longer needs its own latches or pins.
    ReleasePage(left_page, context->transaction_);
    ReleasePage(right_page, context->transaction_);
    for (int i = 0; i < new_internal->GetSize(); i++) {
      SetParent(new_internal->ValueAt(i), new_internal->GetPageId(), context);
    }
    left_page = parent_page;
    right_page = new_page;
  }
}

INDEX_TEMPLATE_ARGUMENTS
void BPLUSTREE_TYPE::Rebalance(Page *page, WriteContext *context) {
  while (true) {
    auto *node = reinterpret_cast<BPlusTreePage *>(page->GetData());
    if (node->IsRootPage()) {
      if (node->IsLeafPage() && node->GetSize() == 0) {
        root_page_id_ = INVALID_PAGE_ID;
        UpdateRootPageId();
        node->SetPageType(IndexPageType::INVALID_INDEX_PAGE);
      } else if (!node->IsLeafPage() && node->GetSize() == 1) {
        const auto child_id = reinterpret_cast<InternalPage *>(node)->ValueAt(0);
        SetParent(child_id, INVALID_PAGE_ID, context);
        root_page_id_ = child_id;
        UpdateRootPageId();
        node->SetPageType(IndexPageType::INVALID_INDEX_PAGE);
      }
      return;
    }
    if (node->GetSize() >= node->GetMinSize()) {
      return;
    }
    auto *parent_page = GetHeldPage(context->transaction_, node->GetParentPageId());
    assert(parent_page != nullptr);
    auto *parent = reinterpret_cast<InternalPage *>(parent_page->GetData());
    const int index = parent->ValueIndex(node->GetPageId());
    assert(index >= 0 && parent->GetSize() >= 2);
    const int sibling_index = index > 0 ? index - 1 : index + 1;
    auto *sibling_page = FetchWritePage(parent->ValueAt(sibling_index), context->transaction_, true);
    auto *sibling = reinterpret_cast<BPlusTreePage *>(sibling_page->GetData());
    if (sibling->GetSize() > sibling->GetMinSize()) {
      if (node->IsLeafPage()) {
        auto *leaf = reinterpret_cast<LeafPage *>(node);
        auto *other = reinterpret_cast<LeafPage *>(sibling);
        if (index > 0) {
          const auto item = other->GetItem(other->GetSize() - 1);
          leaf->InsertAt(0, item.first, item.second);
          other->RemoveAt(other->GetSize() - 1);
          parent->SetKeyAt(index, leaf->KeyAt(0));
        } else {
          const auto item = other->GetItem(0);
          leaf->InsertAt(leaf->GetSize(), item.first, item.second);
          other->RemoveAt(0);
          parent->SetKeyAt(sibling_index, other->KeyAt(0));
        }
      } else {
        auto *internal = reinterpret_cast<InternalPage *>(node);
        auto *other = reinterpret_cast<InternalPage *>(sibling);
        page_id_t moved_child;
        if (index > 0) {
          const int last = other->GetSize() - 1;
          moved_child = other->ValueAt(last);
          internal->InsertAt(0, KeyType{}, moved_child);
          internal->SetKeyAt(1, parent->KeyAt(index));
          parent->SetKeyAt(index, other->KeyAt(last));
          other->RemoveAt(last);
        } else {
          moved_child = other->ValueAt(0);
          internal->InsertAt(internal->GetSize(), parent->KeyAt(sibling_index), moved_child);
          parent->SetKeyAt(sibling_index, other->KeyAt(1));
          other->RemoveAt(0);
          other->SetKeyAt(0, KeyType{});
        }
        SetParent(moved_child, internal->GetPageId(), context);
      }
      return;
    }

    auto *left_page = index > 0 ? sibling_page : page;
    auto *right_page = index > 0 ? page : sibling_page;
    auto *left = reinterpret_cast<BPlusTreePage *>(left_page->GetData());
    auto *right = reinterpret_cast<BPlusTreePage *>(right_page->GetData());
    const int right_index = index > 0 ? index : sibling_index;
    if (node->IsLeafPage()) {
      auto *left_leaf = reinterpret_cast<LeafPage *>(left);
      auto *right_leaf = reinterpret_cast<LeafPage *>(right);
      for (int i = 0; i < right_leaf->GetSize(); i++) {
        const auto item = right_leaf->GetItem(i);
        left_leaf->InsertAt(left_leaf->GetSize(), item.first, item.second);
      }
      left_leaf->SetNextPageId(right_leaf->GetNextPageId());
    } else {
      auto *left_internal = reinterpret_cast<InternalPage *>(left);
      auto *right_internal = reinterpret_cast<InternalPage *>(right);
      // Internal merges pull the separator down from the parent.
      for (int i = 0; i < right_internal->GetSize(); i++) {
        const auto child_id = right_internal->ValueAt(i);
        const auto key = i == 0 ? parent->KeyAt(right_index) : right_internal->KeyAt(i);
        left_internal->InsertAt(left_internal->GetSize(), key, child_id);
        SetParent(child_id, left_internal->GetPageId(), context);
      }
    }
    parent->RemoveAt(right_index);
    right->SetSize(0);
    right->SetPageType(IndexPageType::INVALID_INDEX_PAGE);
    ReleasePage(left_page, context->transaction_);
    ReleasePage(right_page, context->transaction_);
    page = parent_page;
  }
}

/*****************************************************************************
 * UTILITIES AND DEBUG
 *****************************************************************************/
/*
 * Update/Insert root page id in header page(where page_id = 0, header_page is
 * defined under include/page/header_page.h)
 * Call this method everytime root page id is changed.
 * @parameter: insert_record      default value is false. When set to true,
 * insert a record <index_name, root_page_id> into header page instead of
 * updating it.
 */
INDEX_TEMPLATE_ARGUMENTS
void BPLUSTREE_TYPE::UpdateRootPageId(int insert_record) {
  auto *page = buffer_pool_manager_->FetchPage(HEADER_PAGE_ID);
  assert(page != nullptr);
  page->WLatch();
  auto *header_page = static_cast<HeaderPage *>(page);
  if (insert_record != 0 && header_page->InsertRecord(index_name_, root_page_id_)) {
    // The first insertion creates the index's persistent root record.
  } else if (!header_page->UpdateRecord(index_name_, root_page_id_) && root_page_id_ != INVALID_PAGE_ID) {
    header_page->InsertRecord(index_name_, root_page_id_);
  }
  page->WUnlatch();
  buffer_pool_manager_->UnpinPage(HEADER_PAGE_ID, true);
}

/*
 * This method is used for test only
 * Read data from file and insert one by one
 */
INDEX_TEMPLATE_ARGUMENTS
void BPLUSTREE_TYPE::InsertFromFile(const std::string &file_name, Transaction *transaction) {
  int64_t key;
  std::ifstream input(file_name);
  while (input) {
    input >> key;

    KeyType index_key;
    index_key.SetFromInteger(key);
    RID rid(key);
    Insert(index_key, rid, transaction);
  }
}
/*
 * This method is used for test only
 * Read data from file and remove one by one
 */
INDEX_TEMPLATE_ARGUMENTS
void BPLUSTREE_TYPE::RemoveFromFile(const std::string &file_name, Transaction *transaction) {
  int64_t key;
  std::ifstream input(file_name);
  while (input) {
    input >> key;
    KeyType index_key;
    index_key.SetFromInteger(key);
    Remove(index_key, transaction);
  }
}

/**
 * This method is used for debug only, You don't need to modify
 */
INDEX_TEMPLATE_ARGUMENTS
void BPLUSTREE_TYPE::Draw(BufferPoolManager *bpm, const std::string &outf) {
  if (IsEmpty()) {
    LOG_WARN("Draw an empty tree");
    return;
  }
  std::ofstream out(outf);
  out << "digraph G {" << std::endl;
  ToGraph(reinterpret_cast<BPlusTreePage *>(bpm->FetchPage(root_page_id_)->GetData()), bpm, out);
  out << "}" << std::endl;
  out.flush();
  out.close();
}

/**
 * This method is used for debug only, You don't need to modify
 */
INDEX_TEMPLATE_ARGUMENTS
void BPLUSTREE_TYPE::Print(BufferPoolManager *bpm) {
  if (IsEmpty()) {
    LOG_WARN("Print an empty tree");
    return;
  }
  ToString(reinterpret_cast<BPlusTreePage *>(bpm->FetchPage(root_page_id_)->GetData()), bpm);
}

/**
 * This method is used for debug only, You don't need to modify
 * @tparam KeyType
 * @tparam ValueType
 * @tparam KeyComparator
 * @param page
 * @param bpm
 * @param out
 */
INDEX_TEMPLATE_ARGUMENTS
void BPLUSTREE_TYPE::ToGraph(BPlusTreePage *page, BufferPoolManager *bpm, std::ofstream &out) const {
  std::string leaf_prefix("LEAF_");
  std::string internal_prefix("INT_");
  if (page->IsLeafPage()) {
    auto *leaf = reinterpret_cast<LeafPage *>(page);
    // Print node name
    out << leaf_prefix << leaf->GetPageId();
    // Print node properties
    out << "[shape=plain color=green ";
    // Print data of the node
    out << "label=<<TABLE BORDER=\"0\" CELLBORDER=\"1\" CELLSPACING=\"0\" CELLPADDING=\"4\">\n";
    // Print data
    out << "<TR><TD COLSPAN=\"" << leaf->GetSize() << "\">P=" << leaf->GetPageId() << "</TD></TR>\n";
    out << "<TR><TD COLSPAN=\"" << leaf->GetSize() << "\">"
        << "max_size=" << leaf->GetMaxSize() << ",min_size=" << leaf->GetMinSize() << ",size=" << leaf->GetSize()
        << "</TD></TR>\n";
    out << "<TR>";
    for (int i = 0; i < leaf->GetSize(); i++) {
      out << "<TD>" << leaf->KeyAt(i) << "</TD>\n";
    }
    out << "</TR>";
    // Print table end
    out << "</TABLE>>];\n";
    // Print Leaf node link if there is a next page
    if (leaf->GetNextPageId() != INVALID_PAGE_ID) {
      out << leaf_prefix << leaf->GetPageId() << " -> " << leaf_prefix << leaf->GetNextPageId() << ";\n";
      out << "{rank=same " << leaf_prefix << leaf->GetPageId() << " " << leaf_prefix << leaf->GetNextPageId() << "};\n";
    }

    // Print parent links if there is a parent
    if (leaf->GetParentPageId() != INVALID_PAGE_ID) {
      out << internal_prefix << leaf->GetParentPageId() << ":p" << leaf->GetPageId() << " -> " << leaf_prefix
          << leaf->GetPageId() << ";\n";
    }
  } else {
    auto *inner = reinterpret_cast<InternalPage *>(page);
    // Print node name
    out << internal_prefix << inner->GetPageId();
    // Print node properties
    out << "[shape=plain color=pink ";  // why not?
    // Print data of the node
    out << "label=<<TABLE BORDER=\"0\" CELLBORDER=\"1\" CELLSPACING=\"0\" CELLPADDING=\"4\">\n";
    // Print data
    out << "<TR><TD COLSPAN=\"" << inner->GetSize() << "\">P=" << inner->GetPageId() << "</TD></TR>\n";
    out << "<TR><TD COLSPAN=\"" << inner->GetSize() << "\">"
        << "max_size=" << inner->GetMaxSize() << ",min_size=" << inner->GetMinSize() << ",size=" << inner->GetSize()
        << "</TD></TR>\n";
    out << "<TR>";
    for (int i = 0; i < inner->GetSize(); i++) {
      out << "<TD PORT=\"p" << inner->ValueAt(i) << "\">";
      if (i > 0) {
        out << inner->KeyAt(i);
      } else {
        out << " ";
      }
      out << "</TD>\n";
    }
    out << "</TR>";
    // Print table end
    out << "</TABLE>>];\n";
    // Print Parent link
    if (inner->GetParentPageId() != INVALID_PAGE_ID) {
      out << internal_prefix << inner->GetParentPageId() << ":p" << inner->GetPageId() << " -> " << internal_prefix
          << inner->GetPageId() << ";\n";
    }
    // Print leaves
    for (int i = 0; i < inner->GetSize(); i++) {
      auto child_page = reinterpret_cast<BPlusTreePage *>(bpm->FetchPage(inner->ValueAt(i))->GetData());
      ToGraph(child_page, bpm, out);
      if (i > 0) {
        auto sibling_page = reinterpret_cast<BPlusTreePage *>(bpm->FetchPage(inner->ValueAt(i - 1))->GetData());
        if (!sibling_page->IsLeafPage() && !child_page->IsLeafPage()) {
          out << "{rank=same " << internal_prefix << sibling_page->GetPageId() << " " << internal_prefix
              << child_page->GetPageId() << "};\n";
        }
        bpm->UnpinPage(sibling_page->GetPageId(), false);
      }
    }
  }
  bpm->UnpinPage(page->GetPageId(), false);
}

/**
 * This function is for debug only, you don't need to modify
 * @tparam KeyType
 * @tparam ValueType
 * @tparam KeyComparator
 * @param page
 * @param bpm
 */
INDEX_TEMPLATE_ARGUMENTS
void BPLUSTREE_TYPE::ToString(BPlusTreePage *page, BufferPoolManager *bpm) const {
  if (page->IsLeafPage()) {
    auto *leaf = reinterpret_cast<LeafPage *>(page);
    std::cout << "Leaf Page: " << leaf->GetPageId() << " parent: " << leaf->GetParentPageId()
              << " next: " << leaf->GetNextPageId() << std::endl;
    for (int i = 0; i < leaf->GetSize(); i++) {
      std::cout << leaf->KeyAt(i) << ",";
    }
    std::cout << std::endl;
    std::cout << std::endl;
  } else {
    auto *internal = reinterpret_cast<InternalPage *>(page);
    std::cout << "Internal Page: " << internal->GetPageId() << " parent: " << internal->GetParentPageId() << std::endl;
    for (int i = 0; i < internal->GetSize(); i++) {
      std::cout << internal->KeyAt(i) << ": " << internal->ValueAt(i) << ",";
    }
    std::cout << std::endl;
    std::cout << std::endl;
    for (int i = 0; i < internal->GetSize(); i++) {
      ToString(reinterpret_cast<BPlusTreePage *>(bpm->FetchPage(internal->ValueAt(i))->GetData()), bpm);
    }
  }
  bpm->UnpinPage(page->GetPageId(), false);
}

template class BPlusTree<GenericKey<4>, RID, GenericComparator<4>>;
template class BPlusTree<GenericKey<8>, RID, GenericComparator<8>>;
template class BPlusTree<GenericKey<16>, RID, GenericComparator<16>>;
template class BPlusTree<GenericKey<32>, RID, GenericComparator<32>>;
template class BPlusTree<GenericKey<64>, RID, GenericComparator<64>>;

}  // namespace bustub
