// Copyright 2010-2021, Google Inc.
// All rights reserved.
//
// Redistribution and use in source and binary forms, with or without
// modification, are permitted provided that the following conditions are
// met:
//
//     * Redistributions of source code must retain the above copyright
// notice, this list of conditions and the following disclaimer.
//     * Redistributions in binary form must reproduce the above
// copyright notice, this list of conditions and the following disclaimer
// in the documentation and/or other materials provided with the
// distribution.
//     * Neither the name of Google Inc. nor the names of its
// contributors may be used to endorse or promote products derived from
// this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
// "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
// LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
// A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
// OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
// LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
// DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
// THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
// (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

#include "engine/candidate_list.h"

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <limits>
#include <memory>
#include <string>
#include <tuple>
#include <utility>

#include "testing/gunit.h"

namespace mozc {
namespace engine {

class CandidateListTest : public testing::Test {
 protected:
  void SetUp() override {
    main_list_ = std::make_unique<CandidateList>(true);

    main_list_->AddCandidate(0, "0");                 // main0
    main_list_->AddCandidate(1, "1");                 // main1
    sub_list_1_ = main_list_->AddSubCandidateList();  // main2
    main_list_->AddCandidate(2, "2");                 // main3
    main_list_->AddCandidate(3, "3");                 // main4
    main_list_->AddCandidate(4, "4");                 // main5
    main_list_->AddCandidate(5, "5");                 // main6
    sub_list_2_ = main_list_->AddSubCandidateList();  // main7
    main_list_->AddCandidate(6, "6");                 // main8
    main_list_->AddCandidate(7, "7");                 // main9
    main_list_->AddCandidate(8, "8");                 // main10
    main_list_->AddCandidate(9, "9");                 // main11
    main_list_->AddCandidate(10, "10");               // main12

    sub_list_1_->AddCandidate(-1, "-1");  // sub10
    sub_list_1_->AddCandidate(-2, "-2");  // sub11
    sub_list_1_->AddCandidate(-3, "-3");  // sub12
    sub_list_1_->AddCandidate(-4, "-4");  // sub13
    sub_list_1_->AddCandidate(-5, "-5");  // sub14

    sub_sub_list_2_1_ = sub_list_2_->AddSubCandidateList();  // sub20
    sub_list_2_->set_rotate(true);
    sub_list_2_->AddCandidate(21, "21");  // sub21
    sub_list_2_->AddCandidate(22, "22");  // sub22
    sub_list_2_->AddCandidate(23, "23");  // sub23
    sub_list_2_->AddCandidate(24, "24");  // sub24
    sub_list_2_->AddCandidate(25, "25");  // sub25

    sub_sub_list_2_1_->AddCandidate(210, "210");  // subsub210
    sub_sub_list_2_1_->AddCandidate(211, "211");  // subsub211
    sub_sub_list_2_1_->AddCandidate(212, "212");  // subsub212
  }

  std::unique_ptr<CandidateList> main_list_;
  // sub_list_1_ will be initialized on the fly.
  CandidateList* sub_list_1_ = nullptr;
  CandidateList* sub_list_2_ = nullptr;
  CandidateList* sub_sub_list_2_1_ = nullptr;
};

TEST_F(CandidateListTest, MoveToId) {
  // main0
  EXPECT_TRUE(main_list_->MoveToId(0));
  EXPECT_EQ(main_list_->focused_id(), 0);
  EXPECT_EQ(main_list_->focused_index(), 0);

  // main1
  EXPECT_TRUE(main_list_->MoveToId(1));
  EXPECT_EQ(main_list_->focused_id(), 1);
  EXPECT_EQ(main_list_->focused_index(), 1);

  // (main2, sub13)
  EXPECT_TRUE(main_list_->MoveToId(-4));
  EXPECT_EQ(main_list_->focused_id(), -4);
  EXPECT_EQ(main_list_->focused_index(), 2);
  EXPECT_EQ(sub_list_1_->focused_index(), 3);

  // (main7, sub20, subsub210)
  EXPECT_TRUE(main_list_->MoveToId(210));
  EXPECT_EQ(main_list_->focused_id(), 210);
  EXPECT_EQ(main_list_->focused_index(), 7);
  EXPECT_EQ(sub_list_2_->focused_index(), 0);
  EXPECT_EQ(sub_sub_list_2_1_->focused_index(), 0);

  // Invalid IDs
  EXPECT_FALSE(main_list_->MoveToId(13));
  EXPECT_FALSE(main_list_->MoveToId(-6));
  EXPECT_FALSE(main_list_->MoveToId(9999));
}

TEST_F(CandidateListTest, MoveNext) {
  // main0 -> main1
  EXPECT_TRUE(main_list_->MoveToId(0));
  EXPECT_TRUE(main_list_->MoveNext());
  EXPECT_EQ(main_list_->focused_id(), 1);
  EXPECT_EQ(main_list_->focused_index(), 1);

  // main1 -> (main2, sub10)
  EXPECT_TRUE(main_list_->MoveNext());
  EXPECT_EQ(main_list_->focused_id(), -1);
  EXPECT_EQ(main_list_->focused_index(), 2);
  EXPECT_EQ(sub_list_1_->focused_index(), 0);

  // (main2, sub10) -> (main2, sub11)
  EXPECT_TRUE(main_list_->MoveNext());
  EXPECT_EQ(main_list_->focused_id(), -2);
  EXPECT_EQ(main_list_->focused_index(), 2);
  EXPECT_EQ(sub_list_1_->focused_index(), 1);

  // (main2, sub14) -> main3: no rotation
  EXPECT_TRUE(main_list_->MoveToId(-5));
  EXPECT_TRUE(main_list_->MoveNext());
  EXPECT_EQ(main_list_->focused_id(), 2);
  EXPECT_EQ(main_list_->focused_index(), 3);

  // (main7, sub25) -> (main7, sub20, subsub210): rotation
  EXPECT_TRUE(main_list_->MoveToId(25));
  EXPECT_TRUE(main_list_->MoveNext());
  EXPECT_EQ(main_list_->focused_id(), 210);
  EXPECT_EQ(main_list_->focused_index(), 7);
  EXPECT_EQ(sub_list_2_->focused_index(), 0);
  EXPECT_EQ(sub_sub_list_2_1_->focused_index(), 0);

  // (main7, sub20, subsub210) -> (main7, sub20, subsub211)
  EXPECT_TRUE(main_list_->MoveNext());
  EXPECT_EQ(main_list_->focused_id(), 211);
  EXPECT_EQ(main_list_->focused_index(), 7);
  EXPECT_EQ(sub_list_2_->focused_index(), 0);
  EXPECT_EQ(sub_sub_list_2_1_->focused_index(), 1);
}

TEST_F(CandidateListTest, MovePrev) {
  // main1 -> main0
  EXPECT_TRUE(main_list_->MoveToId(1));
  EXPECT_TRUE(main_list_->MovePrev());
  EXPECT_EQ(main_list_->focused_id(), 0);
  EXPECT_EQ(main_list_->focused_index(), 0);

  // (main2, sub10) -> main1: no rotation
  EXPECT_TRUE(main_list_->MoveToId(-1));
  EXPECT_TRUE(main_list_->MovePrev());
  EXPECT_EQ(main_list_->focused_id(), 1);

  // (main7, sub20, subsub210) -> (main7, sub25)
  EXPECT_TRUE(main_list_->MoveToId(210));
  EXPECT_TRUE(main_list_->MovePrev());
  EXPECT_EQ(main_list_->focused_id(), 25);
}

TEST_F(CandidateListTest, MoveNextPage) {
  // main3 -> main9
  EXPECT_TRUE(main_list_->MoveToId(2));
  EXPECT_TRUE(main_list_->MoveNextPage());
  EXPECT_EQ(main_list_->focused_id(), 7);

  // main9 -> main0
  EXPECT_TRUE(main_list_->MoveNextPage());
  EXPECT_EQ(main_list_->focused_id(), 0);

  // (main2, sub10) -> main9: no ratation
  EXPECT_TRUE(main_list_->MoveToId(-1));
  EXPECT_TRUE(main_list_->MoveNextPage());
  EXPECT_EQ(main_list_->focused_id(), 7);

  // (main7, sub20, subsub210) -> (main7, sub20, subsub210)
  EXPECT_TRUE(main_list_->MoveToId(210));
  EXPECT_TRUE(main_list_->MoveNextPage());
  EXPECT_EQ(main_list_->focused_id(), 210);
}

TEST_F(CandidateListTest, MovePrevPage) {
  // main3 -> main9
  EXPECT_TRUE(main_list_->MoveToId(2));
  EXPECT_TRUE(main_list_->MovePrevPage());
  EXPECT_EQ(main_list_->focused_id(), 7);

  // main9 -> main0
  EXPECT_TRUE(main_list_->MovePrevPage());
  EXPECT_EQ(main_list_->focused_id(), 0);

  // (main2, sub10) -> main9: no ratation
  EXPECT_TRUE(main_list_->MoveToId(-1));
  EXPECT_TRUE(main_list_->MovePrevPage());
  EXPECT_EQ(main_list_->focused_id(), 7);

  // (main7, sub20, subsub210) -> (main7, sub20, subsub210)
  EXPECT_TRUE(main_list_->MoveToId(210));
  EXPECT_TRUE(main_list_->MovePrevPage());
  EXPECT_EQ(main_list_->focused_id(), 210);
}

TEST_F(CandidateListTest, MoveToPageIndex) {
  EXPECT_TRUE(main_list_->MoveToId(0));

  // main1
  EXPECT_TRUE(main_list_->MoveToPageIndex(1));
  EXPECT_EQ(main_list_->focused_id(), 1);

  // (main2, sub10)
  EXPECT_TRUE(main_list_->MoveToPageIndex(2));
  EXPECT_EQ(main_list_->focused_id(), -1);

  // main12
  EXPECT_TRUE(main_list_->MoveToId(10));

  // main12 (id 10) is at page index 3 of the last page, whose valid page
  // indexes are [0, 4) as the list has 13 elements in total.
  EXPECT_TRUE(main_list_->MoveToPageIndex(3));
  EXPECT_EQ(main_list_->focused_id(), 10);

  // Regression test for https://github.com/google/mozc/issues/1543.
  // Boundary check: page index 4 points to one past the last candidate.
  EXPECT_FALSE(main_list_->MoveToPageIndex(4));
  EXPECT_EQ(main_list_->focused_id(), 10);

  // invalid index
  EXPECT_FALSE(main_list_->MoveToPageIndex(7));
}

TEST(CandidateViewportTest, DefaultMarginKeepsOneRowAhead) {
  CandidateList list(true);
  for (int i = 0; i < 20; ++i) {
    list.AddCandidate(i, std::to_string(i));
  }
  for (int i = 0; i < 7; ++i) {
    ASSERT_TRUE(list.MoveNext());
  }
  EXPECT_EQ(list.GetVisibleRange().first, 0);
  ASSERT_TRUE(list.MoveNext());
  EXPECT_EQ(list.GetVisibleRange().first, 1);
  list.MoveLast();
  for (int i = 0; i < 8; ++i) {
    ASSERT_TRUE(list.MovePrev());
  }
  EXPECT_EQ(list.GetVisibleRange().first, 10);
}

TEST(CandidateViewportTest, ZeroMarginSequentialNavigationAndWrap) {
  for (size_t total : {1, 8, 9, 10, 12, 18, 19, 100}) {
    for (size_t page_size : {1, 2, 9, 12}) {
      SCOPED_TRACE(total);
      SCOPED_TRACE(page_size);
      CandidateList list(true);
      list.set_page_size(page_size);
      list.SetScrolling(/*fixed_pages=*/false, /*scroll_margin=*/0);
      EXPECT_EQ(list.GetVisibleRange(), (std::pair<size_t, size_t>{0, 0}));
      EXPECT_TRUE(list.visible_candidates().empty());
      EXPECT_FALSE(list.MoveToVisibleIndex(0));
      for (size_t i = 0; i < total; ++i) {
        list.AddCandidate(static_cast<int>(i), std::to_string(i));
      }
      const size_t count = std::min(total, page_size);
      for (size_t i = 0; i < total; ++i) {
        const size_t begin = i >= count ? i - count + 1 : 0;
        EXPECT_EQ(list.focused_index(), i);
        EXPECT_EQ(list.GetVisibleRange(),
                  (std::pair<size_t, size_t>{begin, begin + count}));
        EXPECT_EQ(list.visible_candidates().size(), count);
        ASSERT_TRUE(list.MoveNext());
      }
      EXPECT_EQ(list.focused_index(), 0);
      EXPECT_EQ(list.GetVisibleRange(),
                (std::pair<size_t, size_t>{0, count}));
      ASSERT_TRUE(list.MovePrev());
      for (size_t i = total; i > 0; --i) {
        const size_t index = i - 1;
        const size_t begin = std::min(index, total - count);
        EXPECT_EQ(list.focused_index(), index);
        EXPECT_EQ(list.GetVisibleRange(),
                  (std::pair<size_t, size_t>{begin, begin + count}));
        ASSERT_TRUE(list.MovePrev());
      }
      EXPECT_EQ(list.focused_index(), total - 1);
      list.Clear();
      EXPECT_EQ(list.GetVisibleRange(), (std::pair<size_t, size_t>{0, 0}));
      list.AddCandidate(0, "new");
      EXPECT_EQ(list.GetVisibleRange(), (std::pair<size_t, size_t>{0, 1}));
    }
  }
}

TEST(CandidateViewportTest, FixedPagesKeepTheLastPageShort) {
  CandidateList list(true);
  list.SetScrolling(/*fixed_pages=*/true, /*scroll_margin=*/4);
  EXPECT_TRUE(list.visible_candidates().empty());
  for (int i = 0; i < 20; ++i) {
    list.AddCandidate(i, std::to_string(i));
  }
  for (size_t i = 0; i < list.size(); ++i) {
    EXPECT_EQ(list.GetVisibleRange(), list.GetPageRange(i));
    ASSERT_TRUE(list.MoveNext());
  }
  EXPECT_EQ(list.focused_index(), 0);
  ASSERT_TRUE(list.MovePrev());
  EXPECT_EQ(list.visible_candidates().size(), 2);
  EXPECT_FALSE(list.MoveToVisibleIndex(2));
  ASSERT_TRUE(list.MoveToVisibleIndex(0));
  EXPECT_EQ(list.focused_id(), 18);
  list.SetFocusedVisibleRow(7);
  EXPECT_EQ(list.GetVisibleRange().first, 18);
  ASSERT_TRUE(list.MovePrevPage());
  EXPECT_EQ(list.focused_id(), 9);
  ASSERT_TRUE(list.MoveNextPage());
  EXPECT_EQ(list.GetVisibleRange().first, 18);
  list.SetScrolling(/*fixed_pages=*/false, /*scroll_margin=*/2);
  EXPECT_EQ(list.GetVisibleRange().first, 11);
  list.SetScrolling(/*fixed_pages=*/true, /*scroll_margin=*/2);
  list.set_page_size(5);
  EXPECT_EQ(list.GetVisibleRange().first, 15);
  EXPECT_EQ(list.focused_id(), 18);
}

TEST(CandidateViewportTest, MarginTracksSequentialStepsInBothDirections) {
  for (size_t rows : {1, 2, 3, 6, 9, 12}) {
    for (size_t margin : {0, 1, 2, 3, 4, 5}) {
      SCOPED_TRACE(rows);
      SCOPED_TRACE(margin);
      CandidateList list(true);
      list.set_page_size(rows);
      list.SetScrolling(/*fixed_pages=*/false, margin);
      constexpr size_t kTotal = 23;
      for (size_t i = 0; i < kTotal; ++i) {
        list.AddCandidate(static_cast<int>(i), std::to_string(i));
      }
      const size_t gap = std::min<size_t>({margin, 4, (rows - 1) / 2});
      for (size_t i = 1; i < kTotal; ++i) {
        ASSERT_TRUE(list.MoveNext());
        const size_t end = std::clamp(i + 1 + gap, rows, kTotal);
        EXPECT_EQ(list.GetVisibleRange(), std::make_pair(end - rows, end));
      }
      for (size_t i = kTotal - 1; i > 0; --i) {
        ASSERT_TRUE(list.MovePrev());
        const size_t start = std::min(std::max(i - 1, gap) - gap, kTotal - rows);
        EXPECT_EQ(list.GetVisibleRange(), std::make_pair(start, start + rows));
      }
      ASSERT_TRUE(list.MovePrev());
      EXPECT_EQ(list.GetVisibleRange().first, kTotal - rows);
      ASSERT_TRUE(list.MoveNext());
      EXPECT_EQ(list.GetVisibleRange().first, 0);
    }
  }
}

TEST(CandidateViewportTest, MarginPreservesExplicitPageAndShortcutAnchors) {
  CandidateList list(true);
  list.SetScrolling(/*fixed_pages=*/false, /*scroll_margin=*/2);
  for (int i = 0; i < 30; ++i) {
    list.AddCandidate(i, std::to_string(i));
  }
  ASSERT_TRUE(list.MoveNextPage());
  EXPECT_EQ(list.GetVisibleRange().first, 9);
  ASSERT_TRUE(list.MoveNext());
  EXPECT_EQ(list.GetVisibleRange().first, 9);
  ASSERT_TRUE(list.MoveToVisibleIndex(8));
  EXPECT_EQ(list.focused_id(), 17);
  EXPECT_EQ(list.GetVisibleRange().first, 9);
  ASSERT_TRUE(list.MovePrev());
  EXPECT_EQ(list.GetVisibleRange().first, 9);
  list.Clear();
  CandidateList* child = list.AddSubCandidateList();
  for (int i = 0; i < 12; ++i) {
    child->AddCandidate(i, std::to_string(i));
  }
  for (int i = 0; i < 7; ++i) {
    ASSERT_TRUE(list.MoveNext());
  }
  EXPECT_EQ(child->GetVisibleRange().first, 1);
  list.SetScrolling(/*fixed_pages=*/true, /*scroll_margin=*/2);
  EXPECT_EQ(child->GetVisibleRange().first, 0);
}

TEST(CandidateViewportTest, VisibleShortcutAndLogicalPageAreIndependent) {
  CandidateList list(true);
  for (int i = 0; i < 12; ++i) {
    list.AddCandidate(i, std::to_string(i));
  }
  ASSERT_TRUE(list.MoveToId(9));
  EXPECT_EQ(list.GetVisibleRange(), (std::pair<size_t, size_t>{1, 10}));
  EXPECT_EQ(list.GetPageRange(list.focused_index()),
            (std::pair<size_t, size_t>{9, 12}));
  ASSERT_TRUE(list.MoveToVisibleIndex(0));
  EXPECT_EQ(list.focused_id(), 1);
  EXPECT_EQ(list.GetVisibleRange(), (std::pair<size_t, size_t>{1, 10}));
  ASSERT_TRUE(list.MoveToVisibleIndex(8));
  EXPECT_EQ(list.focused_id(), 9);
  EXPECT_FALSE(list.MoveToVisibleIndex(9));
  EXPECT_FALSE(list.MoveToVisibleIndex(std::numeric_limits<size_t>::max()));
  EXPECT_EQ(list.focused_id(), 9);

  // Explicit page commands keep the legacy page-start selection targets,
  // while the last viewport remains full.
  ASSERT_TRUE(list.MovePrevPage());
  EXPECT_EQ(list.focused_id(), 0);
  ASSERT_TRUE(list.MoveNextPage());
  EXPECT_EQ(list.focused_id(), 9);
  EXPECT_EQ(list.GetVisibleRange(), (std::pair<size_t, size_t>{3, 12}));
  ASSERT_TRUE(list.MoveNextPage());
  EXPECT_EQ(list.focused_id(), 0);
  ASSERT_TRUE(list.MovePrevPage());
  EXPECT_EQ(list.focused_id(), 9);
  EXPECT_EQ(list.GetVisibleRange(), (std::pair<size_t, size_t>{3, 12}));

  list.set_page_size(5);
  EXPECT_EQ(list.GetVisibleRange(), (std::pair<size_t, size_t>{5, 10}));
  list.set_page_size(20);
  EXPECT_EQ(list.GetVisibleRange(), (std::pair<size_t, size_t>{0, 12}));
  list.set_page_size(0);
  EXPECT_EQ(list.page_size(), 1);
  EXPECT_EQ(list.GetVisibleRange(), (std::pair<size_t, size_t>{9, 10}));
}

TEST(CandidateViewportTest, AppOwnedFixedPageUsesFlattenedCandidateOrder) {
  CandidateList list(true);
  list.set_focused(true);
  list.set_page_size(5);  // The external page size is independently supplied.
  for (int i = 0; i < 10; ++i) {
    list.AddCandidate(i, std::to_string(i));
  }
  CandidateList* sub = list.AddSubCandidateList();
  sub->set_focused(true);
  for (int i = 1; i <= 12; ++i) {
    sub->AddCandidate(-i, std::to_string(-i));
  }
  for (int i = 10; i < 13; ++i) {
    list.AddCandidate(i, std::to_string(i));
  }
  // Flat positions 9..17 contain the last initial regular candidate and
  // the first eight nested candidates. The root logical page differs.
  ASSERT_TRUE(list.MoveToId(-8));
  ASSERT_TRUE(list.MoveToFlattenedPageIndex(0, 9));
  EXPECT_EQ(list.focused_id(), 9);
  ASSERT_TRUE(list.MoveToFlattenedPageIndex(8, 9));
  EXPECT_EQ(list.focused_id(), -8);
  ASSERT_TRUE(list.MoveNext());
  EXPECT_EQ(list.focused_id(), -9);
  ASSERT_TRUE(list.MoveToFlattenedPageIndex(4, 9));
  EXPECT_EQ(list.focused_id(), 10);
  ASSERT_TRUE(list.MoveToFlattenedPageIndex(6, 9));
  EXPECT_EQ(list.focused_id(), 12);
  const auto visible = list.GetVisibleRange();
  EXPECT_FALSE(list.MoveToFlattenedPageIndex(7, 9));
  EXPECT_FALSE(list.MoveToFlattenedPageIndex(9, 9));
  EXPECT_FALSE(list.MoveToFlattenedPageIndex(0, 0));
  EXPECT_FALSE(list.MoveToFlattenedPageIndex(
      std::numeric_limits<size_t>::max(), 9));
  EXPECT_EQ(list.focused_id(), 12);
  EXPECT_EQ(list.GetVisibleRange(), visible);
}

TEST(CandidateViewportTest, AppOwnedPageRequiresValidFocus) {
  CandidateList list(true);
  EXPECT_FALSE(list.MoveToFlattenedPageIndex(0, 9));
  list.AddCandidate(0, "regular");
  EXPECT_FALSE(list.MoveToFlattenedPageIndex(0, 9));
  list.set_focused(true);
  CandidateList* empty = list.AddSubCandidateList();
  empty->set_focused(true);
  list.MoveLast();
  EXPECT_FALSE(list.MoveToFlattenedPageIndex(0, 9));
  EXPECT_EQ(list.focused_index(), 1);
}

TEST(CandidateViewportTest, RestoreFocusedNestedViewport) {
  CandidateList source(true);
  CandidateList rebuilt(true);
  for (CandidateList* list : {&source, &rebuilt}) {
    for (int i = 0; i < 10; ++i) {
      list->AddCandidate(i, std::to_string(i));
    }
    CandidateList* sub = list->AddSubCandidateList();
    for (int i = 0; i < 12; ++i) {
      sub->AddCandidate(100 + i, std::to_string(100 + i));
    }
  }
  ASSERT_TRUE(source.MoveToId(111));
  ASSERT_TRUE(source.MovePrev());
  ASSERT_TRUE(source.MovePrev());
  ASSERT_TRUE(rebuilt.MoveToId(109));
  EXPECT_EQ(source.focused_id(), rebuilt.focused_id());
  EXPECT_NE(source.focused_candidate().subcandidate_list().GetVisibleRange(),
            rebuilt.focused_candidate().subcandidate_list().GetVisibleRange());
  rebuilt.RestoreFocusedViewportFrom(source);
  EXPECT_EQ(source.GetVisibleRange(), rebuilt.GetVisibleRange());
  EXPECT_EQ(source.focused_candidate().subcandidate_list().GetVisibleRange(),
            rebuilt.focused_candidate().subcandidate_list().GetVisibleRange());
}

TEST_F(CandidateListTest, Clear) {
  EXPECT_TRUE(main_list_->MoveToId(0));

  main_list_->Clear();
  EXPECT_FALSE(main_list_->MoveToId(0));
  EXPECT_EQ(main_list_->size(), 0);

  main_list_->AddCandidate(500, "500");
  main_list_->AddCandidate(501, "501");

  EXPECT_TRUE(main_list_->MoveNext());
  EXPECT_EQ(main_list_->focused_id(), 501);
  EXPECT_EQ(main_list_->focused_index(), 1);
}

TEST_F(CandidateListTest, Duplication) {
  CandidateList main_list(true);

  main_list.AddCandidate(0, "0");
  main_list.AddCandidate(1, "1");
  main_list.AddCandidate(2, "2");
  main_list.AddCandidate(3, "0");  // dup
  main_list.AddCandidate(4, "0");  // dup
  main_list.AddCandidate(5, "1");  // dup
  CandidateList* sub_list = main_list.AddSubCandidateList();
  sub_list->AddCandidate(6, "0");  // not dup
  sub_list->AddCandidate(7, "7");
  sub_list->AddCandidate(8, "7");  // dup

  EXPECT_EQ(main_list.size(), 4);
  EXPECT_EQ(sub_list->size(), 2);

  main_list.MoveToId(3);
  EXPECT_EQ(main_list.focused_id(), 0);

  main_list.MoveToId(4);
  EXPECT_EQ(main_list.focused_id(), 0);

  main_list.MoveToId(5);
  EXPECT_EQ(main_list.focused_id(), 1);

  main_list.MoveToId(6);
  EXPECT_EQ(main_list.focused_id(), 6);

  main_list.MoveToId(8);
  EXPECT_EQ(main_list.focused_id(), 7);
}

TEST_F(CandidateListTest, FocusedId) {
  CandidateList empty_list(true);
  EXPECT_EQ(empty_list.focused_id(), 0);
}

TEST_F(CandidateListTest, SetPageSize) {
  EXPECT_EQ(main_list_->page_size(), 9);
  // Move to the 10th item.
  EXPECT_TRUE(main_list_->MoveToId(7));

  // Make sure the default values.
  EXPECT_EQ(main_list_->focused_id(), 7);
  EXPECT_EQ(main_list_->focused_index(), 9);
  // [begin, end)
  auto [begin, end] = main_list_->GetPageRange(main_list_->focused_index());
  EXPECT_EQ(begin, 9);
  EXPECT_EQ(end, 13);

  // Change the page size.
  main_list_->set_page_size(11);
  // The id and index should not be changed.
  EXPECT_EQ(main_list_->focused_id(), 7);
  EXPECT_EQ(main_list_->focused_index(), 9);

  // The begin and end should be changed.
  std::tie(begin, end) = main_list_->GetPageRange(main_list_->focused_index());
  EXPECT_EQ(begin, 0);
  EXPECT_EQ(end, 11);
}

TEST_F(CandidateListTest, Attributes) {
  CandidateList main_list(true);

  main_list.AddCandidateWithAttributes(0, "hiragana", HIRAGANA);
  main_list.AddCandidateWithAttributes(1, "f_katakana", FULL_WIDTH | KATAKANA);
  main_list.AddCandidateWithAttributes(2, "h_ascii",
                                       (HALF_WIDTH | ASCII | LOWER));
  main_list.AddCandidateWithAttributes(3, "H_ASCII",
                                       (HALF_WIDTH | ASCII | UPPER));
  // dup entry
  main_list.AddCandidateWithAttributes(4, "h_ascii",
                                       (HALF_WIDTH | ASCII | LOWER));
  main_list.AddCandidateWithAttributes(5, "H_Ascii", (HALF_WIDTH | ASCII));
  main_list.AddCandidateWithAttributes(6, "f_ascii",
                                       (FULL_WIDTH | ASCII | LOWER));

  EXPECT_EQ(main_list.size(), 6);

  EXPECT_FALSE(main_list.MoveNextAttributes(HALF_WIDTH | KATAKANA));

  // h_ascii
  EXPECT_TRUE(main_list.MoveNextAttributes(HALF_WIDTH | ASCII));
  EXPECT_EQ(main_list.focused_id(), 2);
  EXPECT_EQ(main_list.focused_candidate().attributes(),
            (HALF_WIDTH | ASCII | LOWER));

  // H_ASCII
  EXPECT_TRUE(main_list.MoveNextAttributes(HALF_WIDTH | ASCII));
  EXPECT_EQ(main_list.focused_id(), 3);
  EXPECT_EQ(main_list.focused_candidate().attributes(),
            (HALF_WIDTH | ASCII | UPPER));

  // ID:4 (h_ascii) should be skipped because it's a dup.

  // H_Ascii
  EXPECT_TRUE(main_list.MoveNextAttributes(HALF_WIDTH | ASCII));
  EXPECT_EQ(main_list.focused_id(), 5);
  EXPECT_EQ(main_list.focused_candidate().attributes(), (HALF_WIDTH | ASCII));

  // h_ascii / Looped
  EXPECT_TRUE(main_list.MoveNextAttributes(HALF_WIDTH | ASCII));
  EXPECT_EQ(main_list.focused_id(), 2);
}

TEST_F(CandidateListTest, Attributes2) {
  CandidateList main_list(true);

  main_list.AddCandidate(0, "dvd");
  main_list.AddCandidate(1, "DVD");
  main_list.AddCandidateWithAttributes(2, "f_dvd", HIRAGANA);
  // id#3 is dup
  main_list.AddCandidateWithAttributes(3, "f_dvd", FULL_WIDTH | KATAKANA);
  main_list.AddCandidateWithAttributes(4, "h_dvd", (HALF_WIDTH | ASCII));
  // id#5 is dup
  main_list.AddCandidateWithAttributes(5, "h_dvd",
                                       (HALF_WIDTH | ASCII | LOWER));
  main_list.AddCandidateWithAttributes(6, "h_DVD",
                                       (HALF_WIDTH | ASCII | UPPER));
  main_list.AddCandidateWithAttributes(7, "h_Dvd",
                                       (HALF_WIDTH | ASCII | CAPITALIZED));
  // id#8 is dup
  main_list.AddCandidateWithAttributes(8, "f_dvd", (FULL_WIDTH | ASCII));
  // id#9 is dup
  main_list.AddCandidateWithAttributes(9, "f_dvd",
                                       (FULL_WIDTH | ASCII | LOWER));
  main_list.AddCandidateWithAttributes(10, "f_DVD",
                                       (FULL_WIDTH | ASCII | UPPER));
  main_list.AddCandidateWithAttributes(11, "f_Dvd",
                                       (FULL_WIDTH | ASCII | CAPITALIZED));
  // id#12 is dup
  main_list.AddCandidateWithAttributes(12, "h_dvd", HALF_WIDTH | KATAKANA);

  EXPECT_EQ(main_list.size(), 8);

  EXPECT_TRUE(main_list.MoveNextAttributes(FULL_WIDTH | ASCII));

  EXPECT_EQ(main_list.focused_id(), 2);
  EXPECT_EQ(main_list.focused_candidate().attributes(),
            (HIRAGANA | KATAKANA | FULL_WIDTH | ASCII | LOWER));

  EXPECT_TRUE(main_list.MoveNextAttributes(FULL_WIDTH | ASCII));
  EXPECT_EQ(main_list.focused_id(), 10);
  EXPECT_EQ(main_list.focused_candidate().attributes(),
            (FULL_WIDTH | ASCII | UPPER));

  EXPECT_TRUE(main_list.MoveNextAttributes(FULL_WIDTH | ASCII));
  EXPECT_EQ(main_list.focused_id(), 11);
  EXPECT_EQ(main_list.focused_candidate().attributes(),
            (FULL_WIDTH | ASCII | CAPITALIZED));

  EXPECT_TRUE(main_list.MoveNextAttributes(FULL_WIDTH | ASCII));
  EXPECT_EQ(main_list.focused_id(), 2);
}

TEST_F(CandidateListTest, AttributesWithSubList) {
  CandidateList main_list(true);
  main_list.AddCandidate(0, "kanji");

  CandidateList* sub_list = main_list.AddSubCandidateList();
  sub_list->AddCandidateWithAttributes(1, "hiragana", HIRAGANA);
  sub_list->AddCandidateWithAttributes(2, "f_katakana", FULL_WIDTH | KATAKANA);
  sub_list->AddCandidateWithAttributes(3, "h_ascii",
                                       (HALF_WIDTH | ASCII | LOWER));
  sub_list->AddCandidateWithAttributes(4, "H_ASCII",
                                       (HALF_WIDTH | ASCII | UPPER));
  sub_list->AddCandidateWithAttributes(5, "H_Ascii",
                                       (HALF_WIDTH | ASCII | CAPITALIZED));
  EXPECT_EQ(main_list.size(), 2);
  EXPECT_EQ(sub_list->size(), 5);

  // h_ascii
  EXPECT_TRUE(main_list.MoveNextAttributes(HALF_WIDTH | ASCII));
  EXPECT_EQ(main_list.focused_id(), 3);
  EXPECT_EQ(sub_list->focused_candidate().attributes(),
            (HALF_WIDTH | ASCII | LOWER));

  // H_ASCII
  EXPECT_TRUE(main_list.MoveNextAttributes(HALF_WIDTH | ASCII));
  EXPECT_EQ(main_list.focused_id(), 4);
  EXPECT_EQ(sub_list->focused_candidate().attributes(),
            (HALF_WIDTH | ASCII | UPPER));

  // H_Ascii
  EXPECT_TRUE(main_list.MoveNextAttributes(HALF_WIDTH | ASCII));
  EXPECT_EQ(main_list.focused_id(), 5);
  EXPECT_EQ(sub_list->focused_candidate().attributes(),
            (HALF_WIDTH | ASCII | CAPITALIZED));

  // h_ascii / Looped
  EXPECT_TRUE(main_list.MoveNextAttributes(HALF_WIDTH | ASCII));
  EXPECT_EQ(main_list.focused_id(), 3);
  EXPECT_EQ(sub_list->focused_candidate().attributes(),
            (HALF_WIDTH | ASCII | LOWER));
}

TEST_F(CandidateListTest, GetDeepestFocusedCandidate) {
  EXPECT_TRUE(main_list_->MoveToPageIndex(2));
  EXPECT_EQ(main_list_->focused_candidate().id(), 0);
  EXPECT_TRUE(main_list_->focused_candidate().HasSubcandidateList());

  const Candidate& deepest_candidate = main_list_->GetDeepestFocusedCandidate();
  EXPECT_EQ(deepest_candidate.id(), -1);
  EXPECT_FALSE(deepest_candidate.HasSubcandidateList());
}

TEST_F(CandidateListTest, NextAvailableId) {
  EXPECT_EQ(main_list_->next_available_id(), 213);
  EXPECT_EQ(sub_list_1_->next_available_id(), 0);
  EXPECT_EQ(sub_list_2_->next_available_id(), 213);
  EXPECT_EQ(sub_sub_list_2_1_->next_available_id(), 213);

  // Append duplicate candidate.
  // next_available_id should be incremented.
  sub_sub_list_2_1_->AddCandidate(213, "212");
  EXPECT_EQ(main_list_->next_available_id(), 214);
  EXPECT_EQ(sub_sub_list_2_1_->next_available_id(), 214);
}

}  // namespace engine
}  // namespace mozc
