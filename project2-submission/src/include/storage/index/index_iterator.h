//===----------------------------------------------------------------------===//
//
//                         CMU-DB Project (15-445/645)
//                         ***DO NO SHARE PUBLICLY***
//
// Identification: src/include/index/index_iterator.h
//
// Copyright (c) 2018, Carnegie Mellon University Database Group
//
//===----------------------------------------------------------------------===//
/**
 * index_iterator.h
 * For range scan of b+ tree
 */
#pragma once
#include <cstddef>
#include <iterator>
#include <memory>

#include "storage/page/b_plus_tree_leaf_page.h"

namespace bustub {

#define INDEXITERATOR_TYPE IndexIterator<KeyType, ValueType, KeyComparator>

INDEX_TEMPLATE_ARGUMENTS
class IndexIterator {
 public:
  using iterator_category = std::forward_iterator_tag;
  using value_type = MappingType;
  using difference_type = std::ptrdiff_t;
  using pointer = const MappingType *;
  using reference = const MappingType &;

  // you may define your own constructor based on your member variables
  IndexIterator();
  // Takes ownership of a pinned, read-latched leaf page.
  IndexIterator(BufferPoolManager *buffer_pool_manager, Page *page, int index);
  ~IndexIterator();  // NOLINT

  auto IsEnd() -> bool;

  auto operator*() -> const MappingType &;

  auto operator++() -> IndexIterator &;
  auto operator++(int) -> IndexIterator {
    auto previous = *this;
    ++(*this);
    return previous;
  }

  auto operator==(const IndexIterator &itr) const -> bool {
    if (guard_ == nullptr || itr.guard_ == nullptr) {
      return guard_ == itr.guard_;
    }
    return guard_->buffer_pool_manager_ == itr.guard_->buffer_pool_manager_ &&
           guard_->page_->GetPageId() == itr.guard_->page_->GetPageId() && index_ == itr.index_;
  }

  auto operator!=(const IndexIterator &itr) const -> bool { return !(*this == itr); }

 private:
  struct LeafPageGuard {
    LeafPageGuard(BufferPoolManager *buffer_pool_manager, Page *page)
        : buffer_pool_manager_(buffer_pool_manager), page_(page) {}
    ~LeafPageGuard() {
      const auto page_id = page_->GetPageId();
      const bool retired = reinterpret_cast<BPlusTreePage *>(page_->GetData())->IsRetired();
      page_->RUnlatch();
      buffer_pool_manager_->UnpinPage(page_id, false);
      if (retired) {
        buffer_pool_manager_->DeletePage(page_id);
      }
    }
    BufferPoolManager *buffer_pool_manager_;
    Page *page_;
  };

  void AdvancePage();
  std::shared_ptr<LeafPageGuard> guard_;
  int index_{0};
};

}  // namespace bustub
