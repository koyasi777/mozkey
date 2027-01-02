

// Mozkey benchmark: fixed desktop Roman input, without dictionary conversion.

#include <memory>
#include <string>
#include <string_view>

#include "composer/composer.h"
#include "composer/table.h"
#include "config/character_form_manager.h"
#include "protocol/commands.pb.h"
#include "protocol/config.pb.h"
#include "testing/benchmark.h"

namespace mozc::composer {
namespace {

constexpr std::string_view kInput = "nihongo";
constexpr std::string_view kReading = "にほんご";

void MeasureComposer(benchmark::State& state, bool query_each_key) {
  commands::Request request;
  config::Config config;
  config.set_preedit_method(config::Config::ROMAN);
  auto table = std::make_shared<Table>();
  if (!table->InitializeWithRequestAndConfig(request, config)) {
    state.SkipWithError("Roman table initialization failed");
    return;
  }
  config::CharacterFormManager::GetCharacterFormManager()->SetDefaultRule();
  Composer composer(table, request, config);
  // Verify the workload before measuring it.
  for (char key : kInput) {
    composer.InsertCharacter(std::string(1, key));
  }
  if (composer.GetQueryForConversion() != kReading) {
    state.SkipWithError("Unexpected Roman input reading");
    return;
  }
  composer.Reset();
  for (auto _ : state) {
    state.PauseTiming();
    composer.Reset();
    state.ResumeTiming();
    for (char key : kInput) {
      composer.InsertCharacter(std::string(1, key));
      if (query_each_key) {
        const std::string preedit = composer.GetStringForPreedit();
        const std::string query = composer.GetQueryForConversion();
        benchmark::DoNotOptimize(preedit);
        benchmark::DoNotOptimize(query);
      }
    }
    state.PauseTiming();
    const bool valid = composer.GetQueryForConversion() == kReading;
    state.ResumeTiming();
    if (!valid) {
      state.SkipWithError("Unexpected reading after measured input");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations() * kInput.size());
}

void BM_ComposerRomanInput(benchmark::State& state) {
  MeasureComposer(state, false);
}
BENCHMARK(BM_ComposerRomanInput);

void BM_ComposerRomanInputWithQueries(benchmark::State& state) {
  MeasureComposer(state, true);
}
BENCHMARK(BM_ComposerRomanInputWithQueries);

// Only the steady-state typing cost. File decoding, conflict resolution and
// index construction are intentionally outside the measured loop. Use the
// exact same effective rows for an internal and a linked snapshot.
void BM_EnglishSnapshotTyping(benchmark::State& state) {
  commands::Request request;
  config::Config config;
  config.set_enable_english_input_exceptions(true);
  config.set_auto_switch_composition_mode(false);
  config.set_preedit_method(config::Config::ROMAN);
  if (state.range(1)) {
    config.add_english_dictionary_sources()->set_path("/example/words.tsv");
  }
  for (int i = 1; i < state.range(0); ++i) {
    std::string key = "qqqqqqqqqq";
    int number = i;
    for (int j = 1; j < 5; ++j) {
      key[j] = static_cast<char>('a' + number % 26);
      number /= 26;
    }
    auto* row = config.add_english_input_exceptions();
    row->set_input(key);
    row->set_preferred("Example");
  }
  auto* rule = config.add_english_input_exceptions();
  rule->set_input("github");
  rule->set_preferred("GitHub");
  auto table = std::make_shared<Table>();
  if (!table->InitializeWithRequestAndConfig(request, config)) {
    state.SkipWithError("Roman table initialization failed");
    return;
  }
  config::CharacterFormManager::GetCharacterFormManager()->SetDefaultRule();
  Composer composer(table, request, config);
  const std::string_view text = state.range(2) ? "korehagithubdesu" : "nihongo";
  const std::string_view expected = state.range(2) ? "これはGitHubです" : "にほんご";
  auto type = [&]() {
    composer.Reset();
    for (char key : text) {
      commands::KeyEvent event;
      event.set_key_code(key);
      if (!composer.InsertCharacterKeyEvent(event)) return false;
      std::string shown =
          composer.PreferredEnglishSurface(composer.GetStringForPreedit());
      benchmark::DoNotOptimize(shown);
    }
    return composer.PreferredEnglishSurface(composer.GetStringForPreedit()) ==
           expected;
  };
  if (!type()) {
    state.SkipWithError("Unexpected preedit");
    return;
  }
  for (auto _ : state) {
    if (!type()) {
      state.SkipWithError("Preedit changed during measurement");
      break;
    }
  }
  state.SetItemsProcessed(state.iterations() * text.size());
}
BENCHMARK(BM_EnglishSnapshotTyping)
    ->Args({290, 0, 0})
    ->Args({4096, 0, 0})
    ->Args({4096, 1, 0})
    ->Args({290, 0, 1})
    ->Args({4096, 0, 1})
    ->Args({4096, 1, 1});

}  // namespace
}  // namespace mozc::composer
