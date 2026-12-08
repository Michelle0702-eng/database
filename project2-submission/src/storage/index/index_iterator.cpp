/**
 * index_iterator.cpp
 */
#include <cassert>

#include "storage/index/index_iterator.h"

namespace bustub {

/*
 * NOTE: you can change the destructor/constructor method here
 * set your own input parameters
 */
INDEX_TEMPLATE_ARGUMENTS
INDEXITERATOR_TYPE::IndexIterator() = default;

INDEX_TEMPLATE_ARGUMENTS
INDEXITERATOR_TYPE::IndexIterator(BufferPoolManager *buffer_pool_manager, Page *page, int index)
    : guard_(std::make_shared<LeafPageGuard>(buffer_pool_manager, page)), index_(index) {
  AdvancePage();
}

INDEX_TEMPLATE_ARGUMENTS
INDEXITERATOR_TYPE::~IndexIterator() = default;  // NOLINT

INDEX_TEMPLATE_ARGUMENTS
auto INDEXITERATOR_TYPE::IsEnd() -> bool { return guard_ == nullptr; }

INDEX_TEMPLATE_ARGUMENTS
auto INDEXITERATOR_TYPE::operator*() -> const MappingType & {
  assert(!IsEnd());
  return reinterpret_cast<B_PLUS_TREE_LEAF_PAGE_TYPE *>(guard_->page_->GetData())->GetItem(index_);
}

INDEX_TEMPLATE_ARGUMENTS
auto INDEXITERATOR_TYPE::operator++() -> INDEXITERATOR_TYPE & {
  if (!IsEnd()) {
    index_++;
    AdvancePage();
  }
  return *this;
}

INDEX_TEMPLATE_ARGUMENTS
void INDEXITERATOR_TYPE::AdvancePage() {
  while (guard_ != nullptr) {
    auto *leaf = reinterpret_cast<B_PLUS_TREE_LEAF_PAGE_TYPE *>(guard_->page_->GetData());
    if (!leaf->IsRetired() && index_ < leaf->GetSize()) {
      return;
    }
    const auto next_page_id = leaf->GetNextPageId();
    if (next_page_id == INVALID_PAGE_ID) {
      guard_.reset();
      index_ = 0;
      return;
    }
    auto *buffer_pool_manager = guard_->buffer_pool_manager_;
    auto *next_page = buffer_pool_manager->FetchPage(next_page_id);
    if (next_page == nullptr) {
      throw std::runtime_error("No buffer frame available for index iteration");
    }
    // Pin the successor first, but release the old latch before waiting for it.
    // This avoids a scan/delete cycle between neighboring leaves.
    guard_.reset();
    next_page->RLatch();
    guard_ = std::make_shared<LeafPageGuard>(buffer_pool_manager, next_page);
    index_ = 0;
  }
}

template class IndexIterator<GenericKey<4>, RID, GenericComparator<4>>;

template class IndexIterator<GenericKey<8>, RID, GenericComparator<8>>;

template class IndexIterator<GenericKey<16>, RID, GenericComparator<16>>;

template class IndexIterator<GenericKey<32>, RID, GenericComparator<32>>;

template class IndexIterator<GenericKey<64>, RID, GenericComparator<64>>;

}  // namespace bustub
