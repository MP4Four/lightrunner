#include "model.hpp"
#include <algorithm>
#include <chrono>
#include <iomanip>
#include <iostream>
#include <stdexcept>
using namespace ll;

// Retain the old category/item lookup algorithm as a comparison, not production code.
static std::vector<SearchResultGroup> legacyGrouped(const SearchIndex &index, const Model &model,
                                                   const std::wstring &query) {
  const auto matches = index.search(model, query);
  std::vector<SearchResultGroup> groups;
  for (auto &category : model.categories) {
    SearchResultGroup group{category.id, category.name, {}};
    for (int id : matches)
      if (auto item = model.find(id); item && item->category == category.id)
        group.items.push_back(id);
    if (!group.items.empty())
      groups.push_back(std::move(group));
  }
  return groups;
}

template <class F> static double measure(F operation) {
  std::vector<double> samples;
  for (int n = 0; n < 3; ++n) {
    auto start = std::chrono::steady_clock::now();
    auto result = operation();
    auto end = std::chrono::steady_clock::now();
    if (result.empty())
      throw std::runtime_error("benchmark must return matches");
    samples.push_back(std::chrono::duration<double, std::milli>(end - start).count());
  }
  std::sort(samples.begin(), samples.end());
  return samples[1];
}

int main() {
  try {
    SearchIndex index;
    std::cout << "Search + grouping, 20 categories, median of 3 (ms)\n"
                 "items,query,legacy_ms,optimized_ms,speedup\n";
    for (int count : {1000, 5000, 10000}) {
      Model model;
      model.categories.clear();
      for (int n = 0; n < 20; ++n)
        model.categories.push_back({model.nextId++, L"Category " + std::to_wstring(n)});
      for (int n = 0; n < count; ++n) {
        Item item;
        item.category = model.categories[n % model.categories.size()].id;
        item.name = L"Tool " + std::to_wstring(n);
        model.add(std::move(item));
      }
      for (const auto query : {L"tool", L"tool 999"}) {
        auto expected = legacyGrouped(index, model, query);
        auto actual = index.searchGrouped(model, query);
        if (actual.size() != expected.size())
          throw std::runtime_error("group count differs");
        for (size_t n = 0; n < expected.size(); ++n)
          if (actual[n].category != expected[n].category || actual[n].name != expected[n].name ||
              actual[n].items != expected[n].items)
            throw std::runtime_error("grouped result order differs");
        double before = measure([&] { return legacyGrouped(index, model, query); });
        double after = measure([&] { return index.searchGrouped(model, query); });
        std::cout << count << ',' << utf8(query) << ',' << std::fixed << std::setprecision(3)
                  << before << ',' << after << ',' << before / after << '\n';
      }
    }
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
