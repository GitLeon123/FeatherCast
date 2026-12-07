#include "calculator.hpp"
#include "converter.hpp"
#include "app_types.hpp"
#include "background_executor.hpp"
#include "core.hpp"
#include "discovery.hpp"
#include "dpapi_scope.hpp"
#include "emoji.hpp"
#include "extension_protocol.hpp"
#include "json.hpp"
#include "layout_contract.hpp"
#include "run_command.hpp"
#include "settings.hpp"
#include "shortcut.hpp"
#include "input_broker_protocol.hpp"
#include "snippets.hpp"
#include "storage.hpp"
#include "symbols.hpp"
#include "theme.hpp"
#include "text_edit.hpp"
#include "updater.hpp"
#include "test_framework.hpp"

#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <limits>
#include <map>
#include <set>
#include <string_view>

using feathercast::core::ScoreItem;
using feathercast::core::ScoreText;
using feathercast::core::Search;
using feathercast::core::MatchClass;
using feathercast::core::SearchOptions;
using feathercast::core::SearchPrepared;
using feathercast::core::SearchItem;
using feathercast::calculator::TryEvaluate;
using feathercast::converter::TryConvert;
using feathercast::extensions::DiscoverManifests;
using feathercast::extensions::HostActionType;
using feathercast::extensions::LoadManifest;
using feathercast::extensions::ParseActivationResponse;
using feathercast::extensions::ParseManifestJson;
using feathercast::extensions::ParseQueryResponse;
using feathercast::extensions::ResponseSizeAllowed;
using feathercast::snippets::ParseSnippetsDocument;
using feathercast::shortcut::ParseShortcut;
using feathercast::shortcut::PressedModifiers;
using feathercast::shortcut::ShortcutRecorder;
using feathercast::shortcut::ShortcutRuntime;
using feathercast::shortcut::ShouldHandleInLowLevelHook;
using feathercast::shortcut::ToHotKeySpec;
using feathercast::updater::CompareVersionStrings;
using feathercast::updater::ExtractSha256Hex;
using feathercast::updater::IsEligibleRelease;
using feathercast::updater::IsNewerVersion;
using feathercast::updater::ParseGitHubReleaseJson;
using feathercast::updater::SelectInstallerAsset;
using feathercast::updater::SelectSha256Asset;
using feathercast::updater::VerifyFileSha256;

namespace {

std::filesystem::path TestTempRoot(std::wstring_view name) {
  return std::filesystem::temp_directory_path() /
         (std::wstring(name) + L"-" + std::to_wstring(GetCurrentProcessId()));
}

PressedModifiers Mods(bool ctrl = false, bool alt = false, bool shift = false, bool win = false) {
  return {ctrl, alt, shift, win};
}

void AssertPassOnly(const feathercast::shortcut::HookResult& result) {
  assert(!result.consume);
  assert(!result.toggle);
  assert(!result.suppressWinStart);
  assert(!result.deferToggleUntilWinRelease);
}

void AssertRecordingPending(const feathercast::shortcut::RecordingResult& result) {
  assert(result.consume);
  assert(!result.done);
  assert(!result.canceled);
  assert(result.shortcut.empty());
}

void AssertRecordingCanceled(const feathercast::shortcut::RecordingResult& result) {
  assert(result.consume);
  assert(!result.done);
  assert(result.canceled);
  assert(result.shortcut.empty());
}

void AssertRecorded(const feathercast::shortcut::RecordingResult& result, const std::wstring& shortcut) {
  assert(result.consume);
  assert(result.done);
  assert(!result.canceled);
  assert(result.shortcut == shortcut);
}

void WriteUtf8(const std::filesystem::path& path, const std::string& text) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream file(path, std::ios::binary | std::ios::trunc);
  file << text;
}

}  // namespace

int main() {
  // This test account may have no user DPAPI master key.
  feathercast::dpapi::AllowMachineScopeFallbackForTests();
  {
    feathercast::background::Executor executor;
    executor.Start(1);
    std::promise<int> completed;
    auto result = completed.get_future();
    assert(executor.Submit([&](std::stop_token) { completed.set_value(42); }));
    assert(result.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    assert(result.get() == 42);
    executor.Shutdown();
  }
  {
    feathercast::background::Executor executor;
    executor.Start(1);
    std::atomic<int> completed = 0;
    for (int i = 0; i < 5; ++i) {
      assert(executor.Submit([&](std::stop_token) { completed.fetch_add(1); }));
    }
    executor.Shutdown(true);
    assert(completed.load() == 5);
  }

  assert(ScoreText(L"terminal", L"Terminal") == 5000);
  assert(ScoreText(L"term", L"Terminal") > ScoreText(L"trm", L"Terminal"));
  assert(ScoreText(L"calc", L"Calculator") > 0);
  assert(ScoreText(L"xyz", L"Calculator") < 0);
  assert(ScoreText(L"uber", L"Über") > 0);
  assert(ScoreText(L"cafe", L"Cafe\u0301") > 0);

  {
    std::wstring emojiText = L"A\U0001F600B";
    size_t position = 3;
    assert(feathercast::text_edit::PreviousCodePoint(emojiText, position) == 1);
    assert(feathercast::text_edit::ErasePrevious(emojiText, position));
    assert(emojiText == L"AB");
    assert(position == 1);
  }

  {
    const auto simple = TryEvaluate(L"9+9");
    assert(simple && simple->display == L"18");

    const auto precedence = TryEvaluate(L"2+3*4");
    assert(precedence && precedence->display == L"14");

    const auto grouped = TryEvaluate(L"(2+3)*4");
    assert(grouped && grouped->display == L"20");

    const auto decimal = TryEvaluate(L"1,5+2.25");
    assert(decimal && decimal->display == L"3.75");

    const auto percent = TryEvaluate(L"50%");
    assert(percent && percent->display == L"0.5");

    const auto addPercent = TryEvaluate(L"100 + 10%");
    assert(addPercent && addPercent->display == L"110");

    const auto subtractPercent = TryEvaluate(L"100 - 10%");
    assert(subtractPercent && subtractPercent->display == L"90");

    const auto multiplyPercent = TryEvaluate(L"100 * 10%");
    assert(multiplyPercent && multiplyPercent->display == L"10");

    const auto sine = TryEvaluate(L"sin(90)");
    assert(sine && std::fabs(sine->value - 1.0) < 0.000001);

    const auto cosine = TryEvaluate(L"cos(60)");
    assert(cosine && std::fabs(cosine->value - 0.5) < 0.000001);

    const auto tangent = TryEvaluate(L"tan(45)");
    assert(tangent && std::fabs(tangent->value - 1.0) < 0.000001);
    assert(!TryEvaluate(L"tan(90)"));
    assert(!TryEvaluate(L"tan(-270)"));

    const auto root = TryEvaluate(L"sqrt(16)");
    assert(root && root->display == L"4");

    const auto power = TryEvaluate(L"2^3");
    assert(power && power->display == L"8");

    const auto powerRightAssoc = TryEvaluate(L"2**3**2");
    assert(powerRightAssoc && powerRightAssoc->display == L"512");

    assert(!TryEvaluate(L"9+"));
    assert(!TryEvaluate(L"notepad"));

    // A sign binds looser than a power but tighter than * and /.
    const auto negatedPower = TryEvaluate(L"-2^2");
    assert(negatedPower && negatedPower->display == L"-4");
    const auto negativeExponent = TryEvaluate(L"2^-2");
    assert(negativeExponent && negativeExponent->display == L"0.25");
    const auto negativeFactor = TryEvaluate(L"2*-3");
    assert(negativeFactor && negativeFactor->display == L"-6");
    const auto minusMinus = TryEvaluate(L"1--3");
    assert(minusMinus && minusMinus->display == L"4");
    const auto signedGroup = TryEvaluate(L"-(2+3)*2");
    assert(signedGroup && signedGroup->display == L"-10");
    // A sign alone is a number, not a calculation.
    assert(!TryEvaluate(L"-3"));
    assert(!TryEvaluate(L"--3"));

    // Functions need parentheses; a bare name or an unknown word is no math.
    assert(!TryEvaluate(L"sin 30"));
    assert(!TryEvaluate(L"sqrt"));
    assert(!TryEvaluate(L"sqrt 16"));
    assert(!TryEvaluate(L"2+sin"));
    assert(!TryEvaluate(L"foo(2)"));
    assert(!TryEvaluate(L"sqrt(-1)"));
    const auto spacedCall = TryEvaluate(L"sqrt (16)");
    assert(spacedCall && spacedCall->display == L"4");

    // Hex needs digits after the prefix; a lone x is the multiplication sign
    // only between operands.
    assert(!TryEvaluate(L"x"));
    assert(!TryEvaluate(L"0x"));
    assert(!TryEvaluate(L"0x+1"));
    assert(!TryEvaluate(L"0xg"));
    const auto hex = TryEvaluate(L"0xff");
    assert(hex && hex->display == L"255");
    const auto hexSum = TryEvaluate(L"0x10 + 1");
    assert(hexSum && hexSum->display == L"17");
    // Beyond 2^53 the value would silently differ from what was typed.
    assert(!TryEvaluate(L"0x20000000000001"));
    const auto times = TryEvaluate(L"3x4");
    assert(times && times->display == L"12");

    // Results keep up to 15 significant digits and drop binary noise.
    auto shows = [](const wchar_t* input, const wchar_t* display, wchar_t decimal = L'.') {
      const auto result = TryEvaluate(input, decimal);
      return result && result->display == display;
    };
    assert(shows(L"1500000*1.1", L"1650000"));
    assert(shows(L"10000000000+1", L"10000000001"));
    assert(shows(L"0.1+0.2", L"0.3"));
    assert(shows(L"0.1+0.2-0.3", L"0"));
    assert(shows(L"1/1e-12", L"1000000000000"));
    assert(shows(L"1e-12*1", L"1e-12"));
    assert(shows(L"2e3+0", L"2000"));
    assert(shows(L"2/3", L"0.666666666666667"));

    // The locale decimal point decides what the other separator means: it
    // groups thousands only in a well-formed grouped number.
    assert(shows(L"1,000*3", L"3000"));
    assert(shows(L"1,000,000.5+0", L"1000000.5"));
    assert(shows(L"1,5*2", L"3"));
    assert(shows(L"0,500*2", L"1"));
    assert(!TryEvaluate(L"1.000,5*2", L'.'));
    assert(!TryEvaluate(L"1,00,0*2", L'.'));
    assert(shows(L"1.000*3", L"3000", L','));
    assert(shows(L"1.000.000,5+0", L"1000000.5", L','));
    assert(shows(L"1,5*2", L"3", L','));
    assert(shows(L"1.5*2", L"3", L','));
    assert(!TryEvaluate(L"1,000.5*2", L','));

    // Times and dates are not divisions or subtractions.
    assert(!TryEvaluate(L"10:30"));
    assert(!TryEvaluate(L"10:30:15"));
    assert(!TryEvaluate(L"2024-01-15"));
    assert(shows(L"10:2", L"5"));

    // Exact trigonometry at multiples of 90 degrees; tan(90) is undefined.
    assert(!TryEvaluate(L"tan(90)"));
    assert(!TryEvaluate(L"tan(270)"));
    assert(shows(L"sin(180)", L"0"));
    assert(shows(L"cos(90)", L"0"));
    assert(shows(L"sin(-90)", L"-1"));
    assert(shows(L"sin(360)", L"0"));
    assert(shows(L"sin(-360)", L"0"));
    assert(shows(L"tan(180)", L"0"));
    // Tiny negative angles must not snap to exact 0 when adding 360.0.
    const auto tinyPos = TryEvaluate(L"sin(1e-14)");
    const auto tinyNeg = TryEvaluate(L"sin(-1e-14)");
    assert(tinyPos && tinyNeg && tinyNeg->display != L"0");
    assert(tinyNeg->value < 0.0 && std::fabs(tinyNeg->value + tinyPos->value) < 1e-28);
    // Intermediate +/-/*/ overflow to infinity must fail cleanly rather than
    // turning a later division into 0.
    assert(!TryEvaluate(L"1e300 / (1e308 * 2)"));
    assert(!TryEvaluate(L"1e300 / (1e308 + 1e308)"));
    assert(!TryEvaluate(L"1e300 / (-1e308 - 1e308)"));
    assert(!TryEvaluate(L"1e300 / (1e308 / 1e-10)"));

    // More functions, with domain checks.
    assert(shows(L"abs(-3)", L"3"));
    assert(shows(L"round(2.5)", L"3"));
    assert(shows(L"floor(2.7)", L"2"));
    assert(shows(L"ceil(2.1)", L"3"));
    assert(shows(L"ln(e)", L"1"));
    assert(shows(L"log(1000)", L"3"));
    assert(shows(L"log2(8)", L"3"));
    assert(shows(L"exp(0)", L"1"));
    assert(shows(L"2*pi", L"6.28318530717959"));
    assert(!TryEvaluate(L"ln(0)"));
    assert(!TryEvaluate(L"log(-1)"));
    assert(!TryEvaluate(L"log2(0)"));
  }

  {
    // Unit conversions (offline).
    const auto length = TryConvert(L"10 km to mi");
    assert(length && std::fabs(length->value - 6.21371) < 0.001);

    const auto attached = TryConvert(L"10km to mi");
    assert(attached && std::fabs(attached->value - 6.21371) < 0.001);

    const auto mass = TryConvert(L"1 kg in lb");
    assert(mass && std::fabs(mass->value - 2.20462) < 0.001);

    const auto boiling = TryConvert(L"100 c to f");
    assert(boiling && std::fabs(boiling->value - 212.0) < 0.001);

    const auto kelvin = TryConvert(L"0 c to k");
    assert(kelvin && std::fabs(kelvin->value - 273.15) < 0.001);

    const auto arrow = TryConvert(L"5 km -> m");
    assert(arrow && std::fabs(arrow->value - 5000.0) < 0.001);

    const auto dataRate = TryConvert(L"100 mbps to gbps");
    assert(dataRate && std::fabs(dataRate->value - 0.1) < 0.0001);

    const auto powerUnit = TryConvert(L"1 kw to hp");
    assert(powerUnit && std::fabs(powerUnit->value - 1.34102) < 0.001);

    const auto energy = TryConvert(L"1 kwh to j");
    assert(energy && std::fabs(energy->value - 3600000.0) < 0.001);

    // Plural and British spellings convert like their singular forms.
    const auto kilometres = TryConvert(L"10 kilometres to miles");
    assert(kilometres && std::fabs(kilometres->value - 6.21371) < 0.001);
    const auto centimetres = TryConvert(L"250 centimetres to metres");
    assert(centimetres && std::fabs(centimetres->value - 2.5) < 0.001);
    const auto millimetres = TryConvert(L"5 millimetres to cm");
    assert(millimetres && std::fabs(millimetres->value - 0.5) < 0.001);
    const auto millilitres = TryConvert(L"500 millilitres to litres");
    assert(millilitres && std::fabs(millilitres->value - 0.5) < 0.001);
    const auto tons = TryConvert(L"2 tons to kg");
    assert(tons && std::fabs(tons->value - 2000.0) < 0.001);
    const auto tebibytes = TryConvert(L"1 tib to gib");
    assert(tebibytes && std::fabs(tebibytes->value - 1024.0) < 0.001);

    // Cross-category and non-conversions are rejected so the calculator wins.
    assert(!TryConvert(L"10 km to kg"));
    assert(!TryConvert(L"2+3"));
    assert(!TryConvert(L"notepad"));

    // Currency conversion uses an injected rate table (units per 1 USD).
    const std::map<std::wstring, double> rates = {{L"USD", 1.0}, {L"EUR", 0.5}, {L"GBP", 0.8}};
    const auto usdEur = TryConvert(L"100 usd to eur", rates);
    assert(usdEur && std::fabs(usdEur->value - 50.0) < 0.001);

    const auto eurGbp = TryConvert(L"10 eur to gbp", rates);
    assert(eurGbp && std::fabs(eurGbp->value - 16.0) < 0.001);

    // An unknown code paired with a known one is not a unit conversion.
    assert(!TryConvert(L"100 abc to eur", rates));
    // With no rate table, currency codes do not resolve.
    assert(!TryConvert(L"100 usd to eur"));

    // Currency-first amount and "=" connector ("USD 5 = GBP").
    const auto usdGbp = TryConvert(L"USD 5 = GBP", rates);
    assert(usdGbp && std::fabs(usdGbp->value - 4.0) < 0.001);

    // A lone currency converts to the supplied locale currency.
    const auto defaultTarget = TryConvert(L"5 usd", rates, L"EUR");
    assert(defaultTarget && std::fabs(defaultTarget->value - 2.5) < 0.001);

    // Currency-first lone amount also uses the locale currency.
    const auto currencyFirstDefault = TryConvert(L"USD 5", rates, L"EUR");
    assert(currencyFirstDefault && std::fabs(currencyFirstDefault->value - 2.5) < 0.001);

    // Without a locale currency a lone amount is not a conversion.
    assert(!TryConvert(L"5 usd", rates));
    // Same source and locale currency is suppressed (no "5 EUR = 5 EUR").
    assert(!TryConvert(L"5 eur", rates, L"EUR"));

    // Currency symbols expand to their ISO codes ("$5", "EUR5 = $").
    const auto symbolGbp = TryConvert(L"$5 = \u00A3", rates);
    assert(symbolGbp && std::fabs(symbolGbp->value - 4.0) < 0.001);

    const auto symbolDefault = TryConvert(L"$5", rates, L"EUR");
    assert(symbolDefault && std::fabs(symbolDefault->value - 2.5) < 0.001);

    const auto euroSymbol = TryConvert(L"\u20AC5 = $", rates);
    assert(euroSymbol && std::fabs(euroSymbol->value - 10.0) < 0.001);

    // A decimal comma reads like the calculator's: one separator, either kind.
    const auto decimalComma = TryConvert(L"1,5 km to m");
    assert(decimalComma && std::fabs(decimalComma->value - 1500.0) < 0.001);
    const auto attachedComma = TryConvert(L"2,5km to m");
    assert(attachedComma && std::fabs(attachedComma->value - 2500.0) < 0.001);
    const auto commaCurrency = TryConvert(L"1,5 usd to eur", rates);
    assert(commaCurrency && std::fabs(commaCurrency->value - 0.75) < 0.001);
    // Thousands grouping follows the locale decimal point; a mix that does
    // not fit it is rejected rather than guessed.
    const auto englishGrouped = TryConvert(L"1,000.5 km to m", {}, L"", L'.');
    assert(englishGrouped && std::fabs(englishGrouped->value - 1000500.0) < 0.001);
    assert(!TryConvert(L"1.000,5 km to m", {}, L"", L'.'));
    const auto germanGrouped = TryConvert(L"1.000,5 km to m", {}, L"", L',');
    assert(germanGrouped && std::fabs(germanGrouped->value - 1000500.0) < 0.001);
    assert(!TryConvert(L"1,000.5 km to m", {}, L"", L','));
    const auto thousandKm = TryConvert(L"1,000 km to mi", {}, L"", L'.');
    assert(thousandKm && std::fabs(thousandKm->value - 621.371) < 0.001);
    const auto germanComma = TryConvert(L"1,5 km to m", {}, L"", L',');
    assert(germanComma && std::fabs(germanComma->value - 1500.0) < 0.001);
    const auto englishComma = TryConvert(L"1,5 km to m", {}, L"", L'.');
    assert(englishComma && std::fabs(englishComma->value - 1500.0) < 0.001);
    // Non-finite spellings that wcstod accepts are not amounts.
    assert(!TryConvert(L"inf km to m"));
    assert(!TryConvert(L"nan km to m"));
    assert(!TryConvert(L"1e999 km to m"));
    const auto scientific = TryConvert(L"1.5e3 m to km");
    assert(scientific && std::fabs(scientific->value - 1.5) < 0.0001);

    // "cup" is both a volume unit and the Cuban peso code. The unit wins
    // unless the code is written in capitals.
    const std::map<std::wstring, double> cupRates = {
        {L"USD", 1.0}, {L"EUR", 0.5}, {L"CUP", 24.0}};
    const auto cupVolume = TryConvert(L"1 cup to ml", cupRates);
    assert(cupVolume && std::fabs(cupVolume->value - 236.588) < 0.001);
    const auto cupsVolume = TryConvert(L"2 Cup to ml", cupRates);
    assert(cupsVolume && std::fabs(cupsVolume->value - 473.177) < 0.001);
    const auto cupPeso = TryConvert(L"24 CUP to USD", cupRates);
    assert(cupPeso && std::fabs(cupPeso->value - 1.0) < 0.001);
    assert(cupPeso->display == L"1 USD");
    const auto pesoTarget = TryConvert(L"10 usd to CUP", cupRates);
    assert(pesoTarget && std::fabs(pesoTarget->value - 240.0) < 0.001);
    // A lowercase "cup" never turns into a currency query.
    assert(!TryConvert(L"1 cup to eur", cupRates));

    // Tiny results keep their significant digits instead of rounding to 0.
    const auto tinyData = TryConvert(L"1 b to tb");
    assert(tinyData && tinyData->display == L"1e-12 tb");

    // "in" is a unit where a unit belongs, and a connector between units.
    const auto inches = TryConvert(L"5 in to cm");
    assert(inches && std::fabs(inches->value - 12.7) < 0.0001);
    const auto inchesIn = TryConvert(L"5 inch in cm");
    assert(inchesIn && std::fabs(inchesIn->value - 12.7) < 0.0001);

    // Degree signs and temperature symbols.
    const auto degrees = TryConvert(L"100°F to C");
    assert(degrees && std::fabs(degrees->value - 37.7778) < 0.001);
    assert(degrees->display.ends_with(L" °C"));
    const auto boilingDisplay = TryConvert(L"100 c to f");
    assert(boilingDisplay && boilingDisplay->display == L"212 °F");
    const auto toKelvin = TryConvert(L"0 ºc to kelvin");
    assert(toKelvin && toKelvin->display == L"273.15 K");

    // Speeds with slashes.
    const auto highway = TryConvert(L"100 km/h to mph");
    assert(highway && std::fabs(highway->value - 62.1371) < 0.001);
    const auto metersPerSecond = TryConvert(L"10 m/s to km/h");
    assert(metersPerSecond && std::fabs(metersPerSecond->value - 36.0) < 0.0001);
    const auto knots = TryConvert(L"10 kn to km/h");
    assert(knots && std::fabs(knots->value - 18.52) < 0.0001);

    // English words that are also ISO codes ("TOP", "TRY") are no currency
    // query without a connector; common codes and capitals still are.
    const std::map<std::wstring, double> wordRates = {
        {L"USD", 1.0}, {L"EUR", 0.5}, {L"TOP", 2.0}, {L"TRY", 30.0}};
    assert(!TryConvert(L"top 10", wordRates, L"EUR"));
    assert(!TryConvert(L"10 top", wordRates, L"EUR"));
    assert(!TryConvert(L"10 try", wordRates, L"EUR"));
    const auto commonCode = TryConvert(L"10 usd", wordRates, L"EUR");
    assert(commonCode && std::fabs(commonCode->value - 5.0) < 0.001);
    const auto capitalCode = TryConvert(L"10 TOP", wordRates, L"EUR");
    assert(capitalCode && std::fabs(capitalCode->value - 2.5) < 0.001);
    const auto connectorCode = TryConvert(L"30 try to eur", wordRates);
    assert(connectorCode && std::fabs(connectorCode->value - 0.5) < 0.001);
    const auto capitalTry = TryConvert(L"10 TRY to EUR", wordRates);
    assert(capitalTry && std::fabs(capitalTry->value - 10.0 / 60.0) < 0.001);

    // Currency-first queries with glued -> or > work just like =.
    const auto symbolArrow = TryConvert(L"$5->\u20AC", rates);
    assert(symbolArrow && std::fabs(symbolArrow->value - 2.5) < 0.001);
    const auto codeArrow = TryConvert(L"USD 5->EUR", rates);
    assert(codeArrow && std::fabs(codeArrow->value - 2.5) < 0.001);
    const auto codeGreater = TryConvert(L"USD 5>GBP", rates);
    assert(codeGreater && std::fabs(codeGreater->value - 4.0) < 0.001);

    // Extra tokens are rejected instead of being silently discarded.
    assert(!TryConvert(L"100 m per s to min"));
    assert(!TryConvert(L"10 km to mi per hour"));
    assert(!TryConvert(L"10 foo km to mi bar"));

    // Currency conversion rejects overflow and non-positive target rates.
    const std::map<std::wstring, double> badRates = {
        {L"USD", 1.0}, {L"JPY", 150.0}, {L"ZERO", 0.0}, {L"NEG", -2.0}};
    assert(!TryConvert(L"1e308 USD to JPY", badRates));
    assert(!TryConvert(L"10 USD to ZERO", badRates));
    assert(!TryConvert(L"10 USD to NEG", badRates));
  }

  {
    assert(CompareVersionStrings(L"0.2.0", L"0.2.1") < 0);
    assert(CompareVersionStrings(L"v1.10.0", L"1.2.9") > 0);
    assert(CompareVersionStrings(L"1.0.0", L"1.0.0") == 0);
    assert(IsNewerVersion(L"0.2.0", L"v0.3.0"));
    assert(!IsNewerVersion(L"0.3.0", L"v0.2.9"));
    assert(feathercast::updater::ParseVersion(L"2147483647.0"));
    assert(!feathercast::updater::ParseVersion(L"2147483648.0"));
    assert(!feathercast::updater::ParseVersion(L"1.2.3."));
    assert(!feathercast::updater::ParseVersion(L"1.2."));
    assert(!feathercast::updater::ParseVersion(L"1."));
    assert(!feathercast::updater::ParseVersion(L".1.2"));
    assert(!feathercast::updater::ParseVersion(L"1..2"));
    assert(!feathercast::updater::ParseVersion(L"1.2.3.4"));

    const auto release = ParseGitHubReleaseJson(
        "{\"tag_name\":\"v0.3.0\",\"name\":\"FeatherCast 0.3.0\",\"html_url\":\"https://github.com/GenericLeon0/FeatherCast/releases/tag/v0.3.0\","
        "\"draft\":false,\"prerelease\":false,\"assets\":["
        "{\"name\":\"FeatherCast-0.3.0-win64.exe\",\"browser_download_url\":\"https://example.test/FeatherCast-0.3.0-win64.exe\"},"
        "{\"name\":\"FeatherCast-0.3.0-win64.exe.sha256\",\"browser_download_url\":\"https://example.test/FeatherCast-0.3.0-win64.exe.sha256\"}"
        "]}");
    assert(release);
    assert(release->htmlUrl == L"https://github.com/GenericLeon0/FeatherCast/releases/tag/v0.3.0");
    assert(IsEligibleRelease(*release, L"0.2.0"));
    const auto installer = SelectInstallerAsset(*release);
    assert(installer && installer->name == L"FeatherCast-0.3.0-win64.exe");
    const auto hash = SelectSha256Asset(*release, *installer);
    assert(hash && hash->name == L"FeatherCast-0.3.0-win64.exe.sha256");

    // Nested objects (author, uploader) must not shadow top-level or asset
    // fields, \uXXXX escapes decode, and non-HTTPS URLs are rejected.
    const auto nestedRelease = ParseGitHubReleaseJson(
        "{\"author\":{\"name\":\"Wrong Author\",\"html_url\":\"https://evil.test/author\",\"draft\":true},"
        "\"tag_name\":\"v0.5.0\",\"name\":\"Caf\\u00e9 0.5.0\","
        "\"html_url\":\"https://github.com/GenericLeon0/FeatherCast/releases/tag/v0.5.0\","
        "\"draft\":false,\"prerelease\":false,\"assets\":["
        "{\"uploader\":{\"name\":\"Wrong Uploader\",\"browser_download_url\":\"https://evil.test/u\"},"
        "\"name\":\"FeatherCast-0.5.0-win64.exe\",\"browser_download_url\":\"https://example.test/ok.exe\"},"
        "{\"name\":\"insecure.exe\",\"browser_download_url\":\"http://example.test/insecure.exe\"}"
        "]}");
    assert(nestedRelease);
    assert(nestedRelease->name == L"Caf\u00e9 0.5.0");
    assert(nestedRelease->htmlUrl == L"https://github.com/GenericLeon0/FeatherCast/releases/tag/v0.5.0");
    assert(!nestedRelease->draft);
    assert(nestedRelease->assets.size() == 1);
    assert(nestedRelease->assets.front().name == L"FeatherCast-0.5.0-win64.exe");
    assert(nestedRelease->assets.front().browserDownloadUrl == L"https://example.test/ok.exe");

    for (const char* unsafeUrl :
         {"http://github.com/x", "file:///C:/Windows/System32/calc.exe",
          "javascript:alert(1)", "https://", "https://example.com/a b"}) {
      const auto unsafeRelease = ParseGitHubReleaseJson(
          std::string("{\"tag_name\":\"v0.5.0\",\"html_url\":\"") + unsafeUrl +
          "\",\"assets\":[]}");
      assert(unsafeRelease && unsafeRelease->htmlUrl.empty());
    }

    const auto prerelease = ParseGitHubReleaseJson(
        "{\"tag_name\":\"v0.4.0\",\"draft\":false,\"prerelease\":true,\"assets\":[]}");
    assert(prerelease && !IsEligibleRelease(*prerelease, L"0.2.0"));

    const auto extracted = ExtractSha256Hex(
        "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD  file.txt");
    assert(extracted && *extracted == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    // A 128-digit (SHA-512) run is not split into a SHA-256.
    assert(!ExtractSha256Hex(std::string(128, 'a') + "  file.txt"));
    const auto prefixed = ExtractSha256Hex(
        "sha256:ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    assert(prefixed && prefixed->size() == 64);
    const auto signerPins = feathercast::updater::ParseSignerThumbprints(
        L"BA:78:16:BF:8F:01:CF:EA:41:41:40:DE:5D:AE:22:23:B0:03:61:A3:96:17:7A:9C:B4:10:FF:61:F2:00:15:AD;"
        L"invalid");
    assert(signerPins.size() == 1);
    assert(signerPins.front() ==
           L"ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    assert(feathercast::updater::ParseSignerThumbprints(L"").empty());

    const auto tempRoot = TestTempRoot(L"FeatherCastUpdaterCoreTests");
    std::error_code ec;
    std::filesystem::remove_all(tempRoot, ec);
    const auto installedRoot = tempRoot / L"Installed FeatherCast";
    const auto installedExecutable =
        installedRoot / L"bin" / L"FeatherCast.exe";
    assert(feathercast::updater::InstalledRootFromExecutable(
               installedExecutable) == installedRoot);
    assert(!feathercast::updater::InstalledRootFromExecutable(
        tempRoot / L"FeatherCast.exe"));
    assert(!feathercast::updater::InstalledRootFromExecutable(
        installedRoot / L"bin" / L"Other.exe"));
    assert(!feathercast::updater::IsInstalledLayout(installedRoot));
    WriteUtf8(installedExecutable, "binary");
    WriteUtf8(installedRoot / L"Uninstall.exe", "uninstaller");
    assert(feathercast::updater::IsInstalledLayout(installedRoot));
    assert(feathercast::updater::QuoteWindowsCommandLineArgument(
               L"C:\\Program Files\\FeatherCast") ==
           L"\"C:\\Program Files\\FeatherCast\"");
    assert(feathercast::updater::QuoteWindowsCommandLineArgument(
               L"C:\\Program Files\\FeatherCast\\") ==
           L"\"C:\\Program Files\\FeatherCast\\\\\"");
    assert(feathercast::updater::NsisInstallDirectoryArgument(installedRoot) ==
           L"/D=" + installedRoot.wstring());
    assert(feathercast::updater::NsisInstallDirectoryArgument(
               L"C:\\Program Files\\FeatherCast\\") ==
           L"/D=C:\\Program Files\\FeatherCast");
    assert(feathercast::updater::NsisInstallDirectoryArgument(L"C:\\") ==
           L"/D=C:\\");
    assert(feathercast::updater::NsisInstallDirectoryArgument(
               L"C:\\Bad\"Path\\FeatherCast")
               .empty());
    assert(feathercast::updater::NsisInstallDirectoryArgument(
               L"C:\\Bad\nPath\\FeatherCast")
               .empty());
    assert(feathercast::updater::NsisInstallDirectoryArgument(
               L"C:\\Bad\rPath\\FeatherCast")
               .empty());
    WriteUtf8(tempRoot / L"hash.txt", "abc");
    assert(VerifyFileSha256(tempRoot / L"hash.txt",
                            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"));
    assert(!VerifyFileSha256(tempRoot / L"hash.txt",
                             "0000000000000000000000000000000000000000000000000000000000000000"));
    assert(!feathercast::updater::VerifyAuthenticodePublisher(tempRoot / L"hash.txt", L""));
    std::filesystem::remove_all(tempRoot, ec);
  }

  {
    const auto tempRoot = TestTempRoot(L"FeatherCastExtensionCoreTests");
    std::error_code ec;
    std::filesystem::remove_all(tempRoot, ec);

    const auto pluginDir = tempRoot / L"data" / L"plugins" / L"sample";
    WriteUtf8(pluginDir / L"plugin.json",
              "{\"id\":\"sample\",\"name\":\"Sample\",\"version\":\"1.0\",\"dll\":\"sample.dll\"}");
    const auto manifest = LoadManifest(pluginDir / L"plugin.json");
    assert(manifest.manifest);
    assert(manifest.manifest->id == L"sample");
    assert(manifest.manifest->name == L"Sample");
    assert(manifest.manifest->enabled);
    assert(feathercast::extensions::PathInsideDirectory(manifest.manifest->dllPath, pluginDir));

    const auto missing = ParseManifestJson("{\"id\":\"bad\",\"name\":\"Bad\",\"dll\":\"bad.dll\"}",
                                           pluginDir / L"missing.json");
    assert(!missing.manifest);

    const auto escaping = ParseManifestJson("{\"id\":\"bad/path\",\"name\":\"Bad\",\"version\":\"1\",\"dll\":\"bad.dll\"}",
                                            pluginDir / L"bad-id.json");
    assert(!escaping.manifest);

    const auto outside = ParseManifestJson("{\"id\":\"escape\",\"name\":\"Escape\",\"version\":\"1\",\"dll\":\"..\\\\escape.dll\"}",
                                           pluginDir / L"escape.json");
    assert(!outside.manifest);

    // Nested objects must not supply top-level fields; \u escapes decode.
    const auto nested = ParseManifestJson(
        "{\"author\":{\"name\":\"Bob\",\"id\":\"x\"},\"id\":\"nested\","
        "\"name\":\"Caf\\u00e9\",\"version\":\"1\",\"dll\":\"nested.dll\"}",
        pluginDir / L"nested.json");
    assert(nested.manifest && nested.manifest->id == L"nested");
    assert(nested.manifest->name == L"Café");

    const auto exePluginDir = tempRoot / L"exe" / L"plugins" / L"sample";
    WriteUtf8(exePluginDir / L"plugin.json",
              "{\"id\":\"sample\",\"name\":\"Bundled Sample\",\"version\":\"1.0\",\"dll\":\"bundled.dll\"}");
    const auto discovered = DiscoverManifests(tempRoot / L"data", tempRoot / L"exe");
    assert(discovered.manifests.size() == 1);
    assert(discovered.manifests.front().name == L"Sample");

    assert(ResponseSizeAllowed(1));
    assert(ResponseSizeAllowed(feathercast::extensions::kMaxResponseBytes));
    assert(!ResponseSizeAllowed(0));
    assert(!ResponseSizeAllowed(feathercast::extensions::kMaxResponseBytes + 1));

    const auto query = ParseQueryResponse(
        "{\"items\":[{\"id\":\"one\",\"title\":\"One\",\"subtitle\":\"From plugin\","
        "\"keywords\":[\"uno\",\"first\"],\"score\":42,\"iconPath\":\"C:/icon.png\","
        "\"payload\":{\"answer\":1}}]}");
    assert(query && query->items.size() == 1);
    assert(query->items.front().id == L"one");
    assert(query->items.front().title == L"One");
    assert(query->items.front().subtitle == L"From plugin");
    assert(query->items.front().keywords.size() == 2);
    assert(query->items.front().score == 42.0);
    assert(query->items.front().payloadJson.find("\"answer\"") != std::string::npos);
    assert(!ParseQueryResponse("{}"));

    const auto detailQuery = ParseQueryResponse(
        "{\"items\":[{\"id\":\"detail\",\"title\":\"Detail\",\"detail\":{\"type\":\"markdown\","
        "\"title\":\"Info\",\"body\":\"# Heading\\n- Item\"}}]}");
    assert(detailQuery && detailQuery->items.size() == 1);
    assert(detailQuery->items.front().detailType == L"markdown");
    assert(detailQuery->items.front().detailTitle == L"Info");
    assert(detailQuery->items.front().detailBody.find(L"Heading") != std::wstring::npos);

    const auto activation = ParseActivationResponse(
        "{\"handled\":true,\"closeOverlay\":false,\"action\":{\"type\":\"copyText\",\"value\":\"copied\"}}");
    assert(activation);
    assert(activation->handled);
    assert(!activation->closeOverlay);
    assert(activation->action == HostActionType::CopyText);
    assert(activation->value == L"copied");

    const auto setQuery = ParseActivationResponse(
        "{\"handled\":true,\"closeOverlay\":false,\"action\":{\"type\":\"setQuery\",\"value\":\"follow up\"}}");
    assert(setQuery);
    assert(setQuery->handled);
    assert(!setQuery->closeOverlay);
    assert(setQuery->action == HostActionType::SetQuery);
    assert(setQuery->value == L"follow up");

    std::filesystem::remove_all(tempRoot, ec);
  }

  {
    using feathercast::snippets::ParseStatus;
    // The same parser backs snippets_io::Load. A BOM is tolerated, keyword and
    // name are trimmed, and the text is kept verbatim.
    const auto parsed = ParseSnippetsDocument(
        "\xEF\xBB\xBF{\"snippets\":["
        "{\"keyword\":\" sig \",\"name\":\"Email Signature\",\"text\":\"Best,\\nLeon \"}"
        "]}");
    assert(parsed.status == ParseStatus::Valid);
    assert(parsed.snippets.size() == 1);
    assert(parsed.snippets.front().keyword == L"sig");
    assert(parsed.snippets.front().name == L"Email Signature");
    assert(parsed.snippets.front().text == L"Best,\nLeon ");

    // One bad entry rejects the file instead of being dropped on the next save.
    for (const char* entry :
         {"{\"keyword\":\"\",\"name\":\"Missing Keyword\",\"text\":\"x\"}",
          "{\"keyword\":\"bad\",\"name\":\"Missing Text\"}",
          "{\"keyword\":\"empty\",\"name\":\"Empty Text\",\"text\":\"   \"}",
          "\"not an object\""}) {
      const auto invalid = ParseSnippetsDocument(
          std::string("{\"snippets\":[{\"keyword\":\"sig\",\"name\":\"Sig\","
                      "\"text\":\"Best\"},") +
          entry + "]}");
      assert(invalid.status == ParseStatus::InvalidEntry);
      assert(invalid.snippets.empty());
    }
    assert(ParseSnippetsDocument("{\"snippets\":[]}").status ==
           ParseStatus::Valid);
    assert(ParseSnippetsDocument("").status == ParseStatus::InvalidDocument);
    assert(ParseSnippetsDocument("{\"snippets\":{}}").status ==
           ParseStatus::InvalidDocument);
    assert(ParseSnippetsDocument("[]").status == ParseStatus::InvalidDocument);
    // Invalid UTF-8 (e.g. Windows-1252 ANSI bytes) must reject the document so
    // a later save never overwrites the file with U+FFFD replacement chars.
    assert(ParseSnippetsDocument(
               "{\"snippets\":[{\"keyword\":\"k\",\"name\":\"Greeting\","
               "\"text\":\"Gr\xFC\xDF" "e\"}]}")
               .status == ParseStatus::InvalidDocument);
  }

  {
    const auto tempRoot = TestTempRoot(L"FeatherCastPhase5StorageTests");
    std::error_code ec;
    std::filesystem::remove_all(tempRoot, ec);

    feathercast::storage::Storage storage;
    assert(storage.Open(tempRoot / L"feathercast.db"));

    std::vector<feathercast::storage::FileIndexEntry> files = {
      {L"C:\\Users\\Leon\\Documents\\Notes", L"Notes", true, L"C:\\Users\\Leon\\Documents\\Notes", 10, 0, 100},
      {L"C:\\Users\\Leon\\Downloads\\setup.exe", L"setup.exe", false, L"C:\\Users\\Leon\\Downloads\\setup.exe", 11, 42, 100},
    };
    assert(storage.ReplaceFileIndex(files));
    const auto loadedFiles = storage.LoadFileIndex();
    assert(loadedFiles.size() == 2);
    assert(loadedFiles.front().name == L"Notes");
    assert(loadedFiles.front().isDirectory);

    files = {
      {L"C:\\Users\\Leon\\Downloads\\setup.exe", L"setup.exe", false,
       L"C:\\Users\\Leon\\Downloads\\setup.exe", 12, 84, 101},
      {L"C:\\Users\\Leon\\Documents\\todo.txt", L"todo.txt", false,
       L"C:\\Users\\Leon\\Documents\\todo.txt", 13, 21, 101},
    };
    assert(storage.UpdateFileIndex(files));
    const auto updatedFiles = storage.LoadFileIndex();
    assert(updatedFiles.size() == 2);
    assert(updatedFiles.front().name == L"setup.exe");
    assert(updatedFiles.front().size == 84);
    assert(updatedFiles.back().name == L"todo.txt");

    assert(storage.AddClipboardEntry(L"first", L"first", 1, 2));
    assert(storage.AddClipboardEntry(L"second", L"second", 2, 2));
    assert(storage.AddClipboardEntry(L"first", L"first", 3, 2));
    const auto clips = storage.LoadClipboardHistory(10);
    assert(clips.size() == 2);
    assert(clips.front().text == L"first");
    assert(clips.front().capturedAt == 3);
    assert(clips.back().text == L"second");
    assert(storage.ClearClipboardHistory());
    assert(storage.LoadClipboardHistory(10).empty());

    storage.Close();
    WriteUtf8(tempRoot / L"corrupt.db", "not a sqlite database");
    feathercast::storage::Storage recovered;
    assert(recovered.Open(tempRoot / L"corrupt.db"));
    assert(recovered.RecoveredFromCorruption());
    assert(!recovered.QuarantinedPath().empty());
    assert(std::filesystem::exists(recovered.QuarantinedPath()));
    assert(recovered.LoadClipboardHistory().empty());
    recovered.Close();

    const auto legacyPath = tempRoot / L"legacy.db";
    sqlite3* legacyDb = nullptr;
    assert(sqlite3_open16(legacyPath.c_str(), &legacyDb) == SQLITE_OK);
    assert(sqlite3_exec(
               legacyDb,
               "CREATE TABLE clipboard_history ("
               "id INTEGER PRIMARY KEY AUTOINCREMENT,"
               "text TEXT NOT NULL,"
               "preview TEXT NOT NULL,"
               "captured_at INTEGER NOT NULL);"
               "INSERT INTO clipboard_history(text,preview,captured_at) "
               "VALUES('legacy secret','legacy preview',42);"
               "PRAGMA user_version=1;",
               nullptr, nullptr, nullptr) == SQLITE_OK);
    sqlite3_close(legacyDb);

    feathercast::storage::Storage migrated;
    assert(migrated.Open(legacyPath));
    const auto migratedClips = migrated.LoadClipboardHistory();
    assert(migratedClips.size() == 1);
    assert(migratedClips.front().text == L"legacy secret");
    assert(std::filesystem::exists(legacyPath.wstring() + L".pre-v2.bak"));
    migrated.Close();

    assert(sqlite3_open16(legacyPath.c_str(), &legacyDb) == SQLITE_OK);
    sqlite3_stmt* encryptedRow = nullptr;
    assert(sqlite3_prepare_v2(
               legacyDb,
               "SELECT text, encrypted FROM clipboard_history LIMIT 1;",
               -1, &encryptedRow, nullptr) == SQLITE_OK);
    assert(sqlite3_step(encryptedRow) == SQLITE_ROW);
    assert(sqlite3_column_int(encryptedRow, 1) == 1);
    const auto* storedCiphertext =
        static_cast<const wchar_t*>(sqlite3_column_text16(encryptedRow, 0));
    assert(storedCiphertext && std::wstring(storedCiphertext) != L"legacy secret");
    sqlite3_finalize(encryptedRow);
    sqlite3_close(legacyDb);

    std::filesystem::remove_all(tempRoot, ec);
  }

  {
    const auto parsed = feathercast::theme::ParseThemeJson(
        "{\"fontFamily\":\"Cascadia Mono\","
        "\"overlayBackground\":\"#11223380\","
        "\"success\":\"#204060\","
        "\"recording\":\"#B02030\","
        "\"textPrimary\":\"not-a-color\","
        "\"rowRadius\":12,"
        "\"controlRadius\":500}");
    assert(parsed.fontFamily == L"Cascadia Mono");
    assert(std::fabs(parsed.overlayBackground.r - (0x11 / 255.0f)) < 0.001);
    assert(std::fabs(parsed.overlayBackground.a - (0x80 / 255.0f)) < 0.001);
    assert(std::fabs(parsed.textPrimary.r - feathercast::theme::Theme{}.textPrimary.r) < 0.001);
    assert(std::fabs(parsed.success.r - (0x20 / 255.0f)) < 0.001);
    assert(std::fabs(parsed.recording.b - (0x30 / 255.0f)) < 0.001);
    assert(parsed.rowRadius == 12.0f);
    assert(parsed.controlRadius == 20.0f);

    const auto color = feathercast::theme::ParseHexColor(L"#ABCDEF");
    assert(color);
    assert(std::fabs(color->g - (0xCD / 255.0f)) < 0.001);
    assert(!feathercast::theme::ParseHexColor(L"#NOPE"));

    const auto normalized = feathercast::theme::NormalizeTheme(
        feathercast::theme::Theme{});
    for (const auto& surface : feathercast::theme::ThemeTextSurfaces(normalized)) {
      assert(feathercast::theme::CompositedContrastRatio(
                 normalized.textPrimary, surface) >= 4.5f);
      assert(feathercast::theme::CompositedContrastRatio(
                 normalized.textMuted, surface) >= 4.5f);
      assert(feathercast::theme::CompositedContrastRatio(
                 normalized.textDim, surface) >= 4.5f);
      assert(feathercast::theme::CompositedContrastRatio(
                 normalized.sectionText, surface) >= 4.5f);
      assert(feathercast::theme::CompositedContrastRatio(
                 normalized.accentFallback, surface) >= 3.0f);
    }
    const feathercast::theme::Color transparentText{1.0f, 1.0f, 1.0f, 0.2f};
    const feathercast::theme::Color translucentSurface{0.0f, 0.0f, 0.0f,
                                                       0.5f};
    assert(feathercast::theme::CompositedContrastRatio(
               transparentText, translucentSurface) <
           feathercast::theme::ContrastRatio(transparentText,
                                              translucentSurface));

    feathercast::theme::Theme lowContrast;
    // Keep the custom surface family coherent so the shared text token can
    // satisfy the body-text floor on every actual surface. A theme that asks
    // one token to be readable on both dark and mid-grey surfaces has no
    // single 4.5:1 solution; per-surface text roles would be required there.
    lowContrast.overlayBackground = {0.05f, 0.05f, 0.06f, 0.35f};
    lowContrast.settingsBackground = lowContrast.overlayBackground;
    lowContrast.surface = {0.05f, 0.05f, 0.06f, 1.0f};
    lowContrast.surfaceHover = {0.05f, 0.05f, 0.06f, 0.2f};
    lowContrast.selectedBase = lowContrast.surface;
    lowContrast.iconTile = lowContrast.surface;
    lowContrast.textPrimary = {0.5f, 0.5f, 0.5f, 0.1f};
    lowContrast.textMuted = lowContrast.textPrimary;
    lowContrast.textDim = lowContrast.textPrimary;
    lowContrast.sectionText = lowContrast.textPrimary;
    lowContrast.danger = lowContrast.textPrimary;
    lowContrast.success = lowContrast.textPrimary;
    lowContrast.recording = lowContrast.textPrimary;
    lowContrast.accentFallback = lowContrast.textPrimary;
    const auto normalizedLow =
        feathercast::theme::NormalizeTheme(lowContrast);
    for (const auto& surface :
         feathercast::theme::ThemeTextSurfaces(normalizedLow)) {
      assert(feathercast::theme::CompositedContrastRatio(
                 normalizedLow.textPrimary, surface) >= 4.5f);
      assert(feathercast::theme::CompositedContrastRatio(
                 normalizedLow.accentFallback, surface) >= 3.0f);
    }

    const auto customAccent = feathercast::theme::NormalizeAccent(
        {0.01f, 0.02f, 0.03f, 0.18f}, normalized);
    for (const auto& surface :
         feathercast::theme::ThemeTextSurfaces(normalized)) {
      assert(feathercast::theme::CompositedContrastRatio(customAccent,
                                                         surface) >= 3.0f);
    }

    const feathercast::theme::Color window{0.1f, 0.2f, 0.3f, 1.0f};
    const feathercast::theme::Color button{0.4f, 0.5f, 0.6f, 1.0f};
    const feathercast::theme::Color highlight{0.7f, 0.1f, 0.2f, 1.0f};
    const feathercast::theme::Color windowText{0.9f, 0.8f, 0.7f, 1.0f};
    const auto highContrast = feathercast::theme::HighContrastTheme(
        feathercast::theme::Theme{}, window, button, highlight, windowText);
    assert(highContrast.overlayBackground.r == window.r);
    assert(highContrast.surface.r == button.r);
    assert(highContrast.surfaceHover.r == highlight.r);
    assert(highContrast.textMuted.r == windowText.r);
    assert(highContrast.danger.r == highlight.r);
  }

  {
    const auto recording = feathercast::layout::RecordingControls();
    assert(recording.pause.left == 184.0f);
    assert(recording.pause.right == 264.0f);
    assert(recording.stop.left == 272.0f);
    assert(recording.stop.right == 348.0f);
    assert(recording.pause.bottom - recording.pause.top >= 44.0f);
    assert(recording.stop.bottom - recording.stop.top >= 44.0f);
    assert(feathercast::layout::Contains(recording.pause, 200.0f, 20.0f));
    assert(!feathercast::layout::Contains(recording.pause, 264.0f, 20.0f));
    assert(!feathercast::layout::ContainsRounded(recording.panel, 0.0f, 0.0f,
                                                  10.0f));
    assert(feathercast::layout::ContainsRounded(recording.panel, 180.0f, 32.0f,
                                                10.0f));
    const auto volume = feathercast::layout::VolumeControl(440.0f);
    assert(volume.track.left == 28.0f && volume.track.right == 412.0f);
    assert(feathercast::layout::Contains(volume.trackHit, 24.0f, 66.0f));
    const auto filter = feathercast::layout::SettingsFilter(760.0f);
    assert(filter.left < filter.right);
    const auto launcher = feathercast::layout::Launcher(760.0f, false);
    assert(launcher.settings.right - launcher.settings.left >= 44.0f);
    assert(launcher.settings.bottom - launcher.settings.top >= 44.0f);
    const auto close = feathercast::layout::SettingsClose(760.0f);
    assert(close.right - close.left >= 44.0f);
    assert(close.bottom - close.top >= 44.0f);
    const auto defaultText = feathercast::layout::TextMetrics(100);
    const auto largeText = feathercast::layout::TextMetrics(200);
    assert(defaultText.launcherHeaderHeight == 60.0f);
    assert(defaultText.resultRowHeight == 50.0f);
    assert(largeText.launcherHeaderHeight == 84.0f);
    assert(largeText.sectionHeaderHeight == 40.0f);
    assert(largeText.resultRowHeight == 84.0f);
    assert(largeText.settingsRowHeight == 80.0f);
    assert(feathercast::settings::ClampTextSizePercent(250) == 200);
    assert(feathercast::settings::StepTextSizePercent(190, 1) == 200);
    assert(feathercast::layout::DipToPixelsRounded(10.0f, 1.5f) == 15);
  }

  {
    const auto url = feathercast::run_command::Classify(L">example.com/path");
    assert(url);
    assert(url->kind == feathercast::run_command::Kind::OpenTarget);
    assert(url->target == L"https://example.com/path");

    const auto scheme = feathercast::run_command::Classify(L">ms-settings:display");
    assert(scheme);
    assert(scheme->kind == feathercast::run_command::Kind::OpenTarget);
    assert(scheme->target == L"ms-settings:display");

    const auto pathRoot = TestTempRoot(L"FeatherCastRunCommandTests");
    std::filesystem::create_directories(pathRoot);
    const auto pathCommand = feathercast::run_command::Classify(L">\"" + pathRoot.wstring() + L"\"");
    assert(pathCommand);
    assert(pathCommand->kind == feathercast::run_command::Kind::OpenTarget);
    assert(pathCommand->target == pathRoot.wstring());
    std::error_code ec;
    std::filesystem::remove_all(pathRoot, ec);

    const auto shell = feathercast::run_command::Classify(L">echo hello");
    assert(shell);
    assert(shell->kind == feathercast::run_command::Kind::ShellCommand);
    assert(shell->input == L"echo hello");

    // A command that quotes several arguments keeps all of its quotes.
    const auto quotedArgs = feathercast::run_command::Classify(L">\"C:\\Tools\\app.exe\" \"my file.txt\"");
    assert(quotedArgs);
    assert(quotedArgs->kind == feathercast::run_command::Kind::ShellCommand);
    assert(quotedArgs->input == L"\"C:\\Tools\\app.exe\" \"my file.txt\"");
    assert(feathercast::run_command::StripMatchingQuotes(L"'a' 'b'") == L"'a' 'b'");
    assert(feathercast::run_command::StripMatchingQuotes(L" \"C:\\My App\\x.exe\" ") == L"C:\\My App\\x.exe");
    assert(feathercast::run_command::StripMatchingQuotes(L"'it\"s'") == L"it\"s");
    assert(feathercast::run_command::StripMatchingQuotes(L"\"") == L"\"");
    const auto program = feathercast::run_command::Classify(L">notepad.exe");
    assert(program);
    assert(program->kind == feathercast::run_command::Kind::ShellCommand);
    assert(program->input == L"notepad.exe");

    // Launchable files that are not TLDs run as commands instead of becoming URLs.
    for (const wchar_t* name : {L">setup.msi", L">Setup.MSI", L"> services.msc",
                                L">appwiz.cpl", L">regedit.lnk", L">script.js",
                                L">tweak.reg"}) {
      const auto launchable = feathercast::run_command::Classify(name);
      assert(launchable);
      assert(launchable->kind == feathercast::run_command::Kind::ShellCommand);
    }
    const auto dotCom = feathercast::run_command::Classify(L">example.com");
    assert(dotCom && dotCom->kind == feathercast::run_command::Kind::OpenTarget);

    // Relative paths, dot-only runs, malformed hosts, and non-numeric ports
    // must stay ShellCommand rather than becoming https:// URLs.
    for (const wchar_t* notUrl : {L">./build.ps1", L">../script.bat", L">...",
                                  L">.5", L">a..b", L">foo.bar:notaport",
                                  L">foo.bar:0", L">foo.bar:65536",
                                  L">256.0.0.1", L">1.2.3", L">-bad.com",
                                  L">bad-.com"}) {
      assert(!feathercast::run_command::LooksLikeBareUrl(std::wstring_view(notUrl).substr(1)));
      const auto cmd = feathercast::run_command::Classify(notUrl);
      assert(cmd && cmd->kind == feathercast::run_command::Kind::ShellCommand);
    }
    // Valid IPv4 and numeric ports remain OpenTarget.
    for (const wchar_t* validUrl : {L">127.0.0.1", L">192.168.1.1:8080/status",
                                    L">localhost:3000", L">example.com:443/path"}) {
      const auto cmd = feathercast::run_command::Classify(validUrl);
      assert(cmd && cmd->kind == feathercast::run_command::Kind::OpenTarget);
      assert(cmd->target.starts_with(L"https://"));
    }
    // Quoted shell commands keep their outer quotes intact for cmd /s.
    const auto quotedExe = feathercast::run_command::Classify(L">\"my tool.exe\"");
    assert(quotedExe && quotedExe->kind == feathercast::run_command::Kind::ShellCommand);
    assert(quotedExe->input == L"\"my tool.exe\"");
    // UNC paths skip synchronous fs::exists() and fall through cleanly.
    const auto unc = feathercast::run_command::Classify(L">\\\\nonexistent-feathercast-unc\\share");
    assert(unc && unc->kind == feathercast::run_command::Kind::ShellCommand);
  }

  {
    const auto arrows = feathercast::symbols::SearchSymbols(L":arrow", 5);
    assert(!arrows.empty());
    assert(arrows.front().value == L"\u2192" || arrows.front().label.find(L"Arrow") != std::wstring::npos);

    const auto checks = feathercast::symbols::SearchSymbols(L":check", 5);
    assert(!checks.empty());
    assert(checks.front().label.find(L"Check") != std::wstring::npos);

    const auto smiles = feathercast::symbols::SearchSymbols(L":smile", 5);
    assert(!smiles.empty());
    assert(smiles.front().label.find(L"Face") != std::wstring::npos);
  }

  {
    // The generated emoji table must be present and searchable.
    assert(!feathercast::emoji::AllEmoji().empty());
    for (const auto& emoji : feathercast::emoji::AllEmoji()) {
      assert(!emoji.value.empty());
      assert(!emoji.label.empty());
    }

    const auto empty = feathercast::emoji::SearchEmoji(L"", 10);
    assert(empty.size() == 10);

    const auto smile = feathercast::emoji::SearchEmoji(L"smile", 5);
    assert(!smile.empty());
    assert(smile.front().label.find(L"smil") != std::wstring::npos ||
           smile.front().label.find(L"grin") != std::wstring::npos);

    const auto fire = feathercast::emoji::SearchEmoji(L"fire", 5);
    assert(!fire.empty());

    // Non-ASCII labels must fold cleanly without split-word keyword fragments.
    auto findEmojiByLabel = [&](std::wstring_view label) -> const feathercast::symbols::Symbol* {
      for (const auto& entry : feathercast::emoji::AllEmoji()) {
        if (entry.label == label) return &entry;
      }
      return nullptr;
    };
    const auto* reunion = findEmojiByLabel(L"flag: R\u00e9union");
    assert(reunion);
    assert(std::find(reunion->keywords.begin(), reunion->keywords.end(), L"union") ==
           reunion->keywords.end());
    const auto* pinata = findEmojiByLabel(L"pi\u00f1ata");
    assert(pinata);
    assert(std::find(pinata->keywords.begin(), pinata->keywords.end(), L"ata") ==
           pinata->keywords.end());
    const auto* turkiye = findEmojiByLabel(L"flag: T\u00fcrkiye");
    assert(turkiye);
    assert(std::find(turkiye->keywords.begin(), turkiye->keywords.end(), L"rkiye") ==
           turkiye->keywords.end());
    assert(!feathercast::emoji::SearchEmoji(L"reunion", 5).empty());
    assert(!feathercast::emoji::SearchEmoji(L"pinata", 5).empty());
    assert(!feathercast::emoji::SearchEmoji(L"turkiye", 5).empty());
    assert(!feathercast::emoji::SearchEmoji(L"curacao", 5).empty());
  }

  SearchItem terminal;
  terminal.id = L"terminal";
  terminal.kind = L"app";
  terminal.source = L"alias";
  terminal.name = L"Windows Terminal";
  terminal.keywords = {L"wt", L"shell", L"console", L"powershell"};

  SearchItem notepad;
  notepad.id = L"notepad";
  notepad.kind = L"app";
  notepad.source = L"shortcut";
  notepad.name = L"Notepad";

  SearchItem window;
  window.id = L"hwnd:1";
  window.kind = L"window";
  window.name = L"main.cpp - Visual Studio";
  window.processName = L"devenv";

  SearchItem snippet;
  snippet.id = L"snippet:sig";
  snippet.kind = L"snippet";
  snippet.source = L"snippet";
  snippet.name = L"Email Signature";
  snippet.keywords = {L"sig", L"Best,\nLeon"};

  SearchItem clipboard;
  clipboard.id = L"clipboard:1";
  clipboard.kind = L"clipboard";
  clipboard.source = L"clipboard";
  clipboard.name = L"Clipboard Text";
  clipboard.keywords = {L"recent copied value"};

  std::vector<SearchItem> items = {notepad, terminal, window, snippet, clipboard};
  const auto shell = Search(L"shell", items);
  assert(!shell.empty() && shell.front() == 1);

  const auto acronym = Search(L"wt", items);
  assert(!acronym.empty() && acronym.front() == 1);

  const auto cpp = Search(L"studio", items);
  assert(!cpp.empty() && cpp.front() == 2);
  assert(ScoreText(L"termainl", L"Terminal") > 0);

  const auto snippetHit = Search(L"sig", items);
  assert(!snippetHit.empty() && snippetHit.front() == 3);

  const auto clipboardHit = Search(L"copied value", items);
  assert(!clipboardHit.empty() && clipboardHit.front() == 4);

  {
    SearchItem aliased;
    aliased.id = L"resume-builder";
    aliased.name = L"CV Builder";
    aliased.aliases = {L"R\u00e9sum\u00e9"};
    const std::wstring normalized = feathercast::core::Normalize(L"RESUME");
    const auto score = feathercast::core::ScorePreparedItemDetailed(
        normalized, feathercast::core::TokensNormalized(normalized),
        feathercast::core::PrepareSearchItem(aliased), {});
    assert(score.matchClass == MatchClass::ExactName);
    assert(!Search(L"resume", {aliased}).empty());

    using feathercast::core::AliasValidationError;
    const auto valid =
        feathercast::core::ValidateAlias(L"  R\u00e9sum\u00e9  ");
    assert(valid.valid);
    assert(valid.value == L"R\u00e9sum\u00e9");
    assert(valid.normalized == L"resume");
    assert(feathercast::core::AliasesEqual(L"R\u00e9sum\u00e9", L"RESUME"));
    assert(feathercast::core::ValidateAlias(L"   ").error ==
           AliasValidationError::Empty);
    assert(feathercast::core::ValidateAlias(L"two\nlines").error ==
           AliasValidationError::Multiline);
    for (const auto* reserved : {L"@apps", L">shell", L":command"}) {
      assert(feathercast::core::ValidateAlias(reserved).error ==
             AliasValidationError::ReservedPrefix);
    }

    std::map<std::wstring, std::wstring> aliases;
    assert(feathercast::core::SetUniqueAlias(aliases, L"settings", L"prefs"));
    assert(feathercast::core::SetUniqueAlias(aliases, L"settings",
                                             L"preferences"));
    assert(!feathercast::core::SetUniqueAlias(aliases, L"other",
                                              L"PREFERENCES"));
    assert(aliases.size() == 1);
  }

  {
    std::vector<feathercast::core::PreparedSearchItem> prepared;
    for (const auto& item : items) prepared.push_back(feathercast::core::PrepareSearchItem(item));
    SearchOptions options;
    options.limit = 2;
    const auto limited = SearchPrepared(L"i", prepared, {}, options);
    const auto full = Search(L"i", items);
    assert(limited.size() == std::min<size_t>(2, full.size()));
    assert(std::equal(limited.begin(), limited.end(), full.begin()));

    std::atomic<unsigned long long> latestGeneration = 2;
    options.generation = 1;
    options.latestGeneration = &latestGeneration;
    assert(SearchPrepared(L"terminal", prepared, {}, options).empty());
    assert(SearchPrepared(L"   ", prepared, {}, options).empty());
  }

  {
    // ASCII preparation must agree with the Windows Unicode implementation,
    // including control characters and embedded NULs, while mixed Unicode
    // still keeps invariant casing and diacritic folding.
    using namespace feathercast::core;
    auto windowsNormalize = [](const std::wstring& value) {
      auto out = LowerInvariant(FoldDiacritics(value));
      TrimWhitespaceInPlace(out);
      return out;
    };
    for (wchar_t ch = 0; ch < 128; ++ch) {
      for (const auto& value : {std::wstring(1, ch),
                               L" \tA" + std::wstring(1, ch) + L"Z\r\n"}) {
        assert(Normalize(value) == windowsNormalize(value));
      }
    }
    for (const auto* value : {L"", L" \t\r\n", L"Visual Studio Code",
                              L"C:\\Programs\\App.EXE", L" R\u00e9sum\u00e9 ",
                              L"CAF\u00c9", L"\uD55C\uAE00 Notes"}) {
      assert(Normalize(value) == windowsNormalize(value));
    }

    // Stroke and dotted letters fold to their base letter, and whitespace
    // runs collapse, so typed queries match names with odd spacing.
    assert(Normalize(L"\u0141\u00F3d\u017A") == L"lodz");
    assert(Normalize(L"\u00D8resund") == L"oresund");
    assert(Normalize(L"\u0130ndirilenler") == L"indirilenler");
    assert(Normalize(L"stra\u00DFe \u0111\u0127\u0131") == L"stra\u00DFe dhi");
    assert(Normalize(L"visual  studio") == L"visual studio");
    assert(Normalize(L"  visual\t studio \r\n") == L"visual studio");
    assert(Normalize(L"Gr\u00FC\u00DFe  Caf\u00E9") == L"gru\u00DFe cafe");
    assert(ScoreText(L"visual studio", L"Visual  Studio") == 5000);
    assert(ScoreText(L"lodz", L"\u0141\u00F3d\u017A Maps") > 0);
    assert(ScoreText(L"oresund", L"\u00D8resund") == 5000);
    // Persisted invocation keys keep internal whitespace as it was.
    assert(StableInvocationKey(L"app", L"My  App") != StableInvocationKey(L"app", L"My App"));

    // Skipping weaker approximate fields must still consider stronger literal
    // matches in an alias or keyword, even after the name already matched.
    SearchItem aliased;
    aliased.name = L"Terminal Preview";
    aliased.aliases = {L"terminal"};
    assert(ScoreItem(L"terminal", aliased, {}) == 608100.0);
    SearchItem keyword;
    keyword.name = L"Terminal";
    keyword.keywords = {L"termainl"};
    const auto normalized = Normalize(L"termainl");
    const auto score = ScorePreparedItemDetailed(
        normalized, TokensNormalized(normalized), PrepareSearchItem(keyword), {});
    assert(score.matchClass == MatchClass::FieldPrefix);
    assert(score.text == 4100.0);
  }

  {
    // Equal names and scores have the same corpus order for full, capped and
    // parallel searches. The corpus is large enough to enable worker splitting.
    SearchItem repeated;
    repeated.name = L"Application";
    std::vector<feathercast::core::PreparedSearchItem> corpus(
        20004, feathercast::core::PrepareSearchItem(repeated));
    SearchOptions options;
    options.maxWorkers = 1;
    options.limit = corpus.size();
    const auto all = SearchPrepared(L"application", corpus, {}, options);
    assert(all.size() == corpus.size());
    for (size_t i = 0; i < all.size(); ++i) assert(all[i] == i);
    options.maxWorkers = 4;
    const auto parallel = SearchPrepared(L"application", corpus, {}, options);
    assert(parallel == all);
    options.limit = 17;
    const auto limited = SearchPrepared(L"application", corpus, {}, options);
    assert(limited.size() == options.limit);
    assert(std::equal(limited.begin(), limited.end(), all.begin()));
    options.limit = 0;
    assert(SearchPrepared(L"application", corpus, {}, options).empty());
    std::vector<size_t> candidates{19000, 25, 7000, corpus.size()};
    options.candidateIndices = &candidates;
    options.limit = 2;
    assert(SearchPrepared(L"application", corpus, {}, options) ==
           std::vector<size_t>({25, 7000}));
    assert(SearchPrepared(L"  ", corpus, {}, options) ==
           std::vector<size_t>({19000, 25}));
    candidates.clear();
    assert(SearchPrepared(L"application", corpus, {}, options).empty());
  }

  {
    auto matchClassFor = [](const std::wstring& query,
                            const SearchItem& item) {
      const std::wstring normalized = feathercast::core::Normalize(query);
      return feathercast::core::ScorePreparedItemDetailed(
                 normalized, feathercast::core::TokensNormalized(normalized),
                 feathercast::core::PrepareSearchItem(item), {})
          .matchClass;
    };

    SearchItem exactItem;
    exactItem.name = L"Terminal";
    assert(matchClassFor(L"terminal", exactItem) == MatchClass::ExactName);
    assert(matchClassFor(L"term", exactItem) == MatchClass::NamePrefix);

    SearchItem boundaryItem;
    boundaryItem.name = L"Visual Studio Code";
    assert(matchClassFor(L"studio", boundaryItem) ==
           MatchClass::NameBoundary);
    assert(matchClassFor(L"visual code", boundaryItem) ==
           MatchClass::NameBoundary);

    SearchItem fieldItem;
    fieldItem.name = L"Console Host";
    fieldItem.keywords = {L"shell terminal"};
    assert(matchClassFor(L"shell", fieldItem) == MatchClass::FieldPrefix);

    assert(matchClassFor(L"termainl", exactItem) == MatchClass::Typo);
    assert(matchClassFor(L"trm", exactItem) == MatchClass::General);
    assert(matchClassFor(L"xyz", exactItem) == MatchClass::None);

    auto referenceDistance = [](const std::wstring& a,
                                const std::wstring& b) {
      const size_t rows = a.size() + 1;
      const size_t columns = b.size() + 1;
      std::vector<int> matrix(rows * columns, 0);
      auto at = [&](size_t row, size_t column) -> int& {
        return matrix[row * columns + column];
      };
      for (size_t row = 0; row < rows; ++row) at(row, 0) = static_cast<int>(row);
      for (size_t column = 0; column < columns; ++column) {
        at(0, column) = static_cast<int>(column);
      }
      for (size_t row = 1; row < rows; ++row) {
        for (size_t column = 1; column < columns; ++column) {
          const int cost = a[row - 1] == b[column - 1] ? 0 : 1;
          at(row, column) = std::min(
              {at(row - 1, column) + 1, at(row, column - 1) + 1,
               at(row - 1, column - 1) + cost});
          if (row > 1 && column > 1 &&
              a[row - 1] == b[column - 2] &&
              a[row - 2] == b[column - 1]) {
            at(row, column) =
                std::min(at(row, column), at(row - 2, column - 2) + 1);
          }
        }
      }
      return at(a.size(), b.size());
    };

    std::vector<std::wstring> shortStrings{L""};
    for (int length = 1; length <= 6; ++length) {
      for (int bits = 0; bits < (1 << length); ++bits) {
        std::wstring value;
        for (int bit = 0; bit < length; ++bit) {
          value.push_back((bits & (1 << bit)) != 0 ? L'b' : L'a');
        }
        shortStrings.push_back(std::move(value));
      }
    }
    for (const auto& a : shortStrings) {
      for (const auto& b : shortStrings) {
        const int exact = referenceDistance(a, b);
        for (const int maximum : {0, 1, 2, 3}) {
          const int bounded = feathercast::core::DamerauLevenshteinDistance(
              a, b, maximum);
          if (bounded != std::min(exact, maximum + 1)) {
            std::wcerr << L"distance mismatch a=" << a << L" b=" << b
                       << L" max=" << maximum << L" expected="
                       << std::min(exact, maximum + 1) << L" actual="
                       << bounded << L"\n";
          }
          assert(bounded == std::min(exact, maximum + 1));
        }
      }
    }
    // Exercise row-buffer boundaries, edits near the band edges, and reuse
    // after switching between stack and larger thread-local buffers.
    for (const size_t length : {5u, 31u, 62u, 63u, 64u, 65u, 90u}) {
      std::wstring original;
      for (size_t i = 0; i < length; ++i) original.push_back(i % 3 == 0 ? L'b' : L'a');
      auto swapped = original;
      std::swap(swapped[length / 2], swapped[length / 2 + 1]);
      auto replaced = original;
      replaced.front() = L'c';
      replaced.back() = L'c';
      const std::vector<std::wstring> variants = {
          original, swapped, replaced, original.substr(1), L"b" + original};
      for (const auto& a : variants) {
        for (const auto& b : variants) {
          const int exact = referenceDistance(a, b);
          for (const int maximum : {0, 1, 2, 3}) {
            assert(feathercast::core::DamerauLevenshteinDistance(a, b, maximum) ==
                   std::min(exact, maximum + 1));
          }
        }
      }
    }
  }

  {
    std::vector<feathercast::core::PreparedSearchItem> corpus;
    for (int i = 0; i < 300; ++i) {
      SearchItem item;
      item.id = L"item:" + std::to_wstring(i);
      item.name = i % 3 == 0 ? L"Application Studio " + std::to_wstring(i)
                             : L"Utility Application " + std::to_wstring(i);
      item.keywords = {L"application", L"tool"};
      item.pinned = i % 29 == 0;
      item.usageCount = i % 17;
      corpus.push_back(feathercast::core::PrepareSearchItem(item));
    }
    SearchOptions unlimited;
    const auto all = SearchPrepared(L"application", corpus, {}, unlimited);
    SearchOptions limitedOptions;
    limitedOptions.limit = 17;
    const auto limited =
        SearchPrepared(L"application", corpus, {}, limitedOptions);
    assert(limited.size() == 17);
    assert(std::equal(limited.begin(), limited.end(), all.begin()));

    std::vector<size_t> candidates;
    for (size_t index = 0; index < corpus.size(); index += 7) {
      candidates.push_back(index);
    }
    std::vector<size_t> expected;
    for (const auto index : all) {
      if (index % 7 == 0 && expected.size() < limitedOptions.limit) {
        expected.push_back(index);
      }
    }
    limitedOptions.candidateIndices = &candidates;
    assert(SearchPrepared(L"application", corpus, {}, limitedOptions) == expected);
  }

  const double base = ScoreItem(L"notepad", notepad, {});
  const double recent = ScoreItem(L"notepad", notepad, {L"notepad"});
  assert(recent > base);

  SearchItem plainCode;
  plainCode.id = L"plain-code";
  plainCode.kind = L"app";
  plainCode.name = L"Code";

  SearchItem pinnedCode = plainCode;
  pinnedCode.id = L"pinned-code";
  pinnedCode.pinned = true;
  assert(ScoreItem(L"code", pinnedCode, {}) > ScoreItem(L"code", plainCode, {}));

  SearchItem usedCode = plainCode;
  usedCode.id = L"used-code";
  usedCode.usageCount = 5;
  usedCode.lastUsed = 1000;
  assert(ScoreItem(L"code", usedCode, {}) > ScoreItem(L"code", plainCode, {}));

  SearchItem codeBlocks;
  codeBlocks.id = L"codeblocks";
  codeBlocks.kind = L"app";
  codeBlocks.name = L"CodeBlocks";

  SearchItem visualStudioCode;
  visualStudioCode.id = L"vscode";
  visualStudioCode.kind = L"app";
  visualStudioCode.name = L"Visual Studio Code";
  visualStudioCode.keywords = {L"code"};
  visualStudioCode.usageCount = 20;
  visualStudioCode.lastUsed = 1000;
  assert(ScoreItem(L"code", codeBlocks, {}) >
         ScoreItem(L"code", visualStudioCode, {L"vscode"}));

  {
    const long long now = 1750000000;

    // Personalization cannot promote a weaker boundary match over a name
    // prefix; it only reorders results within the same match class.
    SearchItem dailyDriver;
    dailyDriver.id = L"vscode-daily";
    dailyDriver.kind = L"app";
    dailyDriver.name = L"Visual Studio Code";
    dailyDriver.usageCount = 30;
    dailyDriver.lastUsed = now;
    assert(ScoreItem(L"code", codeBlocks, {}, now) >
           ScoreItem(L"code", dailyDriver, {L"vscode-daily"}, now));

    SearchItem coldBoundary = dailyDriver;
    coldBoundary.id = L"cold-boundary";
    coldBoundary.usageCount = 0;
    coldBoundary.lastUsed = 0;
    assert(ScoreItem(L"code", dailyDriver, {L"vscode-daily"}, now) >
           ScoreItem(L"code", coldBoundary, {}, now));

    // Recency decays over time.
    SearchItem aged = dailyDriver;
    const double fresh = ScoreItem(L"code", aged, {}, now);
    aged.lastUsed = now - 30LL * 86400;
    const double monthOld = ScoreItem(L"code", aged, {}, now);
    aged.lastUsed = now - 365LL * 86400;
    const double yearOld = ScoreItem(L"code", aged, {}, now);
    assert(fresh > monthOld && monthOld > yearOld);

    // Frequency keeps counting past the old cap of 20, with diminishing returns.
    auto scoreWithUsage = [&](int usage) {
      SearchItem item = dailyDriver;
      item.usageCount = usage;
      return ScoreItem(L"code", item, {}, now);
    };
    assert(scoreWithUsage(100) > scoreWithUsage(20));
    assert(scoreWithUsage(10) - scoreWithUsage(5) > scoreWithUsage(105) - scoreWithUsage(100));

    // Exact-name matches stay dominant over any usage-boosted prefix match.
    SearchItem exactCode;
    exactCode.id = L"exact-code";
    exactCode.kind = L"app";
    exactCode.name = L"Code";
    SearchItem hotPrefix = dailyDriver;
    hotPrefix.name = L"Code Insiders";
    hotPrefix.usageCount = 500;
    assert(ScoreItem(L"code", exactCode, {}, now) > ScoreItem(L"code", hotPrefix, {L"vscode-daily"}, now));

    // camelCase boundaries earn boundary credit.
    assert(ScoreText(L"fb", L"FooBar") > ScoreText(L"fb", L"foobar"));
    assert(ScoreText(L"bar", L"FooBar") > ScoreText(L"bar", L"xxxbar"));
  }

  {
    // Normalization changes the length of some text: a Hangul syllable
    // decomposes into two or three jamo. Positions found in the normalized
    // text must still line up with the case-preserved text that decides word
    // boundaries.
    using feathercast::core::BoundaryText;
    using feathercast::core::MatchPreparedText;
    using feathercast::core::Normalize;
    using feathercast::core::PrepareField;
    using feathercast::core::SearchFieldKind;
    const std::wstring syllables = L"\uD55C\uAE00";
    assert(Normalize(syllables).size() > syllables.size());

    const auto spaced = PrepareField(syllables + L" Docs", 1.0, SearchFieldKind::Name);
    assert(BoundaryText(syllables + L" Docs", spaced.normalized).size() ==
           spaced.normalized.size());
    assert(spaced.BoundaryBeforeIndex(spaced.normalized.find(L"docs")));
    assert(MatchPreparedText(L"docs", spaced).matchClass == MatchClass::NameBoundary);

    const auto camel = PrepareField(syllables + L"FooBar", 1.0, SearchFieldKind::Name);
    assert(BoundaryText(syllables + L"FooBar", camel.normalized).size() ==
           camel.normalized.size());
    assert(camel.BoundaryBeforeIndex(camel.normalized.find(L"bar")));
    assert(MatchPreparedText(L"bar", camel).matchClass == MatchClass::NameBoundary);
    // Inside a word there is no boundary, and the match ends at the text end.
    assert(MatchPreparedText(L"oba", camel).matchClass == MatchClass::General);
    assert(MatchPreparedText(L"r", camel).Matched());

    // The same holds through the public scoring entry points.
    assert(ScoreText(L"bar", syllables + L"FooBar") >
           ScoreText(L"bar", syllables + L"xxxbar"));
    SearchItem korean;
    korean.id = L"korean";
    korean.name = syllables + L" Notes";
    assert(!Search(L"notes", {korean}).empty());
    assert(!Search(L"\uD55C\uAE00", {korean}).empty());

    // Accents that fold away keep the lengths equal.
    const auto accented = PrepareField(L"Caf\u00E9Bar", 1.0, SearchFieldKind::Name);
    assert(BoundaryText(L"Caf\u00E9Bar", accented.normalized).size() ==
           accented.normalized.size());
    assert(accented.BoundaryBeforeIndex(accented.normalized.find(L"bar")));
    assert(MatchPreparedText(L"bar", accented).matchClass == MatchClass::NameBoundary);
  }

  {
    // A query made only of punctuation has no words. It matches nothing but
    // literal occurrences in names, keywords and aliases, never every path.
    SearchItem plusName;
    plusName.id = L"plus";
    plusName.kind = L"app";
    plusName.name = L"Notepad++";
    plusName.targetPath = L"C:\\Tools\\notepad.exe";
    SearchItem plain;
    plain.id = L"plain";
    plain.kind = L"app";
    plain.name = L"Terminal";
    plain.targetPath = L"C:\\Windows\\System32\\terminal.exe";
    plain.launchTarget = L"C:\\Windows\\System32\\terminal.exe";
    SearchItem dotted;
    dotted.id = L"dotted";
    dotted.kind = L"window";
    dotted.name = L"main.cpp - Visual Studio";
    const std::vector<SearchItem> corpus = {plusName, plain, dotted};

    // Every path has a dot or a backslash, but paths do not count.
    assert(Search(L"\\", corpus).empty());
    assert(Search(L"-", corpus) == std::vector<size_t>({2}));
    assert(Search(L".", corpus) == std::vector<size_t>({2}));
    assert(Search(L"+", corpus) == std::vector<size_t>({0}));
    assert(Search(L"++", corpus) == std::vector<size_t>({0}));
    assert(Search(L"?!", corpus).empty());
    assert(Search(L"..", corpus).empty());
    // Ordinary queries and the empty query keep their behavior.
    assert(Search(L"   ", corpus).size() == corpus.size());
    assert(!Search(L"notepad", corpus).empty());
  }

  {
    using feathercast::json::Parse;
    using feathercast::json::Value;

    const auto doc = Parse(R"({"a": [1, -2.5e2, "xy"], "b": {"c": true, "d": null}})");
    assert(doc && doc->type == Value::Type::Object);
    const Value* a = doc->Find("a");
    assert(a && a->type == Value::Type::Array && a->array.size() == 3);
    assert(a->array[0].number == 1 && a->array[1].number == -250);
    assert(a->array[2].str == "xy");
    const Value* b = doc->Find("b");
    assert(b && b->Find("c")->boolean && b->Find("d")->type == Value::Type::Null);

    // \uXXXX escapes decode to UTF-8, including surrogate pairs. The inputs are
    // built with an explicit backslash char to keep this source file pure ASCII.
    const char BS = 0x5C;
    const std::string umlaut = std::string("\"x") + BS + "u00e4\"";      // "xä"
    assert(Parse(umlaut)->str == "x\xC3\xA4");                            // a-umlaut in UTF-8
    const std::string smiley = std::string("\"") + BS + "ud83d" + BS + "ude00\"";  // "😀"
    assert(Parse(smiley)->str == "\xF0\x9F\x98\x80");                     // U+1F600 in UTF-8

    assert(!Parse(""));
    assert(!Parse("{"));
    assert(!Parse(R"({"a": 1,})"));
    assert(!Parse(R"({"a": "unterminated)"));
    assert(!Parse("{} trailing"));
    assert(Parse("{}") && Parse("[]") && Parse("  42  "));

    // Editors on Windows save a UTF-8 byte order mark; one is skipped, two are
    // not JSON.
    const auto bom = Parse("\xEF\xBB\xBF{\"a\": 1}");
    assert(bom && bom->Find("a") && bom->Find("a")->number == 1);
    assert(!Parse("\xEF\xBB\xBF\xEF\xBB\xBF{}"));
    assert(!Parse("\xEF\xBB\xBF"));

    // A number with no finite double value is rejected instead of becoming
    // infinity; one below the smallest double reads as zero.
    assert(!Parse("1e400"));
    assert(!Parse("[-1e400]"));
    assert(!Parse(R"({"a": 123456789e999})"));
    const auto underflow = Parse("[1e-400]");
    assert(underflow && underflow->array.size() == 1 &&
           underflow->array[0].number == 0.0);
    const auto large = Parse("1.7e308");
    assert(large && std::isfinite(large->number));

    // Strict RFC 8259 number grammar and UTF-8 validation in both Parse and Validate.
    using feathercast::json::Validate;
    static_assert(sizeof(Value) <= sizeof(std::string) + 8);
    for (const char* invalidJson :
         {"01", "-01", ".5", "-.5", "1.", "-0.", "+1", "1e", "1e+", "1e-",
          R"({"a": 01})", R"({"b": .5})", R"({"c": 1.})",
          "\"Gr\xFC\xDF" "e\"", "\"\xC0\xAF\"", "\"\xED\xA0\x80\""}) {
      assert(!Parse(invalidJson));
      assert(!Validate(invalidJson));
    }
    for (const char* validJson :
         {"0", "-0", "0.5", "-0.5", "0e5", "[1e-400]", R"({"ok":true})"}) {
      assert(Parse(validJson));
      assert(Validate(validJson));
    }
    // Value copy/move semantics across tagged union states.
    const Value copiedDoc = *doc;
    assert(copiedDoc.type == Value::Type::Object && copiedDoc.Find("a")->array.size() == 3);
    Value movedDoc = copiedDoc;
    Value assigned;
    assigned = std::move(movedDoc);
    assert(assigned.type == Value::Type::Object &&
           assigned.Find("b")->Find("c")->boolean);

    // ToInteger accepts exactly the values the target type can hold. 2^63 and
    // 2^31 are the first values past the signed maxima, but static_cast of
    // them is undefined.
    using feathercast::json::ToInteger;
    assert(ToInteger<long long>(1234567890123.0) == 1234567890123LL);
    assert(ToInteger<long long>(-2.9) == -2);
    assert(ToInteger<long long>(-9223372036854775808.0) ==
           std::numeric_limits<long long>::min());
    assert(ToInteger<long long>(9223372036854774784.0) ==
           9223372036854774784LL);
    assert(!ToInteger<long long>(9223372036854775808.0));
    assert(!ToInteger<long long>(1e30));
    assert(!ToInteger<long long>(-1e30));
    assert(!ToInteger<long long>(std::numeric_limits<double>::infinity()));
    assert(!ToInteger<long long>(std::numeric_limits<double>::quiet_NaN()));
    assert(ToInteger<int>(2147483647.0) == std::numeric_limits<int>::max());
    assert(ToInteger<int>(-2147483648.0) == std::numeric_limits<int>::min());
    assert(!ToInteger<int>(2147483648.0));
    assert(!ToInteger<int>(-2147483649.0));
  }

  {
    namespace fs = feathercast::settings;

    fs::Settings original;
    original.shortcut = L"Ctrl+Shift+P";
    original.recentApps = {L"app:one", L"app:two"};
    original.pinnedApps = {L"app:pinned"};
    original.hiddenApps = {L"app:hidden"};
    original.appAliases[std::wstring(L"vs") + wchar_t(0xE4)] = L"line1\nline2\t\"quoted\"";  // key with a-umlaut
    original.commandAliases[L"settings"] = L"prefs";
    original.pinnedItems = {L"command:settings", L"snippet:sig"};
    original.recentItems = {L"quicklink:docs"};
    original.usageStats[L"app:one"] = {42, 1750000000};
    original.compactMode = true;
    original.autoFitResultHeight = false;
    original.animationLevel = fs::AnimationLevel::Reduced;
    original.customAccentColor = L"#ff0000";
    original.textSizePercent = 120;
    original.lastUpdateAttempt = 1234567890000;
    original.lastUpdateCheck = 1234567890123;
    original.dismissedUpdateVersion = L"1.2.3";
    original.overlayWidth = 800;
    original.maxResults = 120;
    original.showStoreApps = false;
    original.privacyConsentVersion = 1;
    original.clipboardHistoryEnabled = true;
    original.clipboardHistoryLimit = 25;
    original.clipboardRetentionDays = 14;
    original.clipboardExcludedApps = {L"C:\\Secret\\Editor.exe"};
    original.fileIndexEnabled = true;
    original.fileIndexMaxEntries = 2500;
    original.fileIndexRoots = {L"C:\\Work", L"D:\\Projects"};
    original.fileIndexExcludePatterns = {L"**\\.git\\**", L"*.tmp"};
    original.diagnosticsEnabled = true;
    original.onboardingShown = true;
    original.currencyRatesOnline = false;
    original.quicklinks.push_back({L"docs", L"My \"Docs\"", L"C:\\Users\\Leon\\Docs"});

    const fs::Settings copy = fs::ParseSettings(fs::SerializeSettings(original));
    assert(copy.onboardingShown);
    assert(!copy.currencyRatesOnline);
    assert(copy.shortcut == original.shortcut);
    assert(copy.recentApps == original.recentApps);
    assert(copy.pinnedApps == original.pinnedApps);
    assert(copy.hiddenApps == original.hiddenApps);
    assert(copy.appAliases == original.appAliases);
    assert(copy.commandAliases == original.commandAliases);
    assert(copy.pinnedItems == original.pinnedItems);
    assert(copy.recentItems == original.recentItems);
    assert(copy.usageStats.size() == 1);
    assert(copy.usageStats.at(L"app:one").launches == 42);
    assert(copy.usageStats.at(L"app:one").lastUsed == 1750000000);
    assert(copy.compactMode == original.compactMode);
    assert(copy.autoFitResultHeight == original.autoFitResultHeight);
    assert(copy.animationLevel == original.animationLevel);
    assert(copy.customAccentColor == original.customAccentColor);
    assert(copy.textSizePercent == original.textSizePercent);
    assert(copy.lastUpdateAttempt == original.lastUpdateAttempt);
    assert(copy.lastUpdateCheck == original.lastUpdateCheck);
    assert(copy.dismissedUpdateVersion == original.dismissedUpdateVersion);
    assert(copy.overlayWidth == original.overlayWidth);
    assert(copy.maxResults == original.maxResults);
    assert(copy.showStoreApps == original.showStoreApps);
    assert(copy.privacyConsentVersion == original.privacyConsentVersion);
    assert(copy.clipboardHistoryEnabled == original.clipboardHistoryEnabled);
    assert(copy.clipboardHistoryLimit == original.clipboardHistoryLimit);
    assert(copy.clipboardRetentionDays == original.clipboardRetentionDays);
    assert(copy.clipboardExcludedApps == original.clipboardExcludedApps);
    assert(copy.fileIndexEnabled == original.fileIndexEnabled);
    assert(copy.fileIndexMaxEntries == original.fileIndexMaxEntries);
    assert(copy.fileIndexRoots == original.fileIndexRoots);
    assert(copy.fileIndexExcludePatterns == original.fileIndexExcludePatterns);
    assert(copy.diagnosticsEnabled == original.diagnosticsEnabled);
    assert(copy.searchEngines == original.searchEngines);
    fs::Settings noSearchEngines;
    noSearchEngines.searchEngines.clear();
    const auto emptySearchEngines =
        fs::ParseSettings(fs::SerializeSettings(noSearchEngines));
    assert(emptySearchEngines.searchEngines.empty());
    assert(fs::ParseSettings(R"({"searchEngines": {}})")
               .searchEngines.empty());
    assert(!fs::ParseSettings("{}").searchEngines.empty());
    // Keywords are looked up in lowercase, so they load lowercased; an exact
    // lowercase keyword wins over a differently cased duplicate.
    const auto casedEngines = fs::ParseSettings(
        R"({"searchEngines": {"G": "https://upper/%s", "Yt": "https://yt/%s", "g": "https://lower/%s"}})");
    assert(casedEngines.searchEngines.size() == 2);
    assert(casedEngines.searchEngines.at(L"g") == L"https://lower/%s");
    assert(casedEngines.searchEngines.at(L"yt") == L"https://yt/%s");
    assert(fs::ParseSettings(R"({"searchEngines": {"DDG": "https://d/%s"}})")
               .searchEngines.at(L"ddg") == L"https://d/%s");
    assert(copy.quicklinks.size() == 1);
    assert(copy.quicklinks[0].keyword == L"docs");
    assert(copy.quicklinks[0].name == L"My \"Docs\"");
    assert(copy.quicklinks[0].target == L"C:\\Users\\Leon\\Docs");

    const auto versionTwo = fs::ParseSettingsDocument(
        R"({"schemaVersion":2,"shortcut":"Ctrl+Space"})");
    assert(versionTwo.status == fs::ParseStatus::Valid);
    assert(versionTwo.documentVersion == 2);
    assert(versionTwo.value.commandAliases.empty());
    assert(versionTwo.value.pinnedItems.empty());
    assert(versionTwo.value.recentItems.empty());
    assert(versionTwo.value.clipboardRetentionDays == 0);
    assert(versionTwo.value.clipboardExcludedApps.empty());
    assert(versionTwo.value.fileIndexExcludePatterns.empty());

    const auto versionThree = fs::ParseSettingsDocument(
        R"({"schemaVersion":3,"commandAliases":{"settings":" prefs ","bad":"@apps","duplicate":"PREFS"},"pinnedItems":["command:settings"],"recentItems":["snippet:sig"],"clipboardRetentionDays":30,"clipboardExcludedApps":["C:\\Secret.exe"],"fileIndexExcludePatterns":["**\\node_modules\\**"]})");
    assert(versionThree.status == fs::ParseStatus::Valid);
    assert(versionThree.documentVersion == 3);
    assert(versionThree.value.commandAliases.size() == 1);
    assert(versionThree.value.commandAliases.at(L"settings") == L"prefs");
    assert(versionThree.value.pinnedItems ==
           (std::vector<std::wstring>{L"command:settings"}));
    assert(versionThree.value.recentItems ==
           (std::vector<std::wstring>{L"snippet:sig"}));
    assert(versionThree.value.clipboardRetentionDays == 30);
    assert(versionThree.value.clipboardExcludedApps ==
           (std::vector<std::wstring>{L"C:\\Secret.exe"}));
    assert(versionThree.value.fileIndexExcludePatterns ==
           (std::vector<std::wstring>{L"**\\node_modules\\**"}));

    const auto futureVersion =
        fs::ParseSettingsDocument(R"({"schemaVersion":4})");
    assert(futureVersion.status == fs::ParseStatus::UnsupportedVersion);
    assert(futureVersion.documentVersion == 4);
    assert(fs::SerializeSettings(original).find("\"schemaVersion\": 3") !=
           std::string::npos);

    for (const auto level : {fs::AnimationLevel::Off,
                             fs::AnimationLevel::Reduced,
                             fs::AnimationLevel::Full}) {
      fs::Settings animationSettings;
      animationSettings.animationLevel = level;
      const std::string serialized = fs::SerializeSettings(animationSettings);
      assert(fs::ParseSettings(serialized).animationLevel == level);
      const std::string legacyValue =
          level == fs::AnimationLevel::Off
              ? "\"animationsEnabled\": false"
              : "\"animationsEnabled\": true";
      assert(serialized.find(legacyValue) != std::string::npos);
    }

    assert(fs::ParseSettings("{}").animationLevel == fs::AnimationLevel::Full);
    assert(fs::ParseSettings(R"({"animationsEnabled": false})")
               .animationLevel == fs::AnimationLevel::Off);
    assert(fs::ParseSettings(R"({"animationsEnabled": true})")
               .animationLevel == fs::AnimationLevel::Full);
    assert(fs::ParseSettings(
               R"({"animationLevel": "reduced", "animationsEnabled": false})")
               .animationLevel == fs::AnimationLevel::Reduced);
    assert(fs::ParseSettings(
               R"({"animationLevel": "invalid", "animationsEnabled": false})")
               .animationLevel == fs::AnimationLevel::Off);

    assert(!fs::AnimationAllowed(fs::AnimationLevel::Off,
                                 fs::AnimationKind::Fade));
    assert(fs::AnimationAllowed(fs::AnimationLevel::Reduced,
                                fs::AnimationKind::Fade));
    assert(fs::AnimationAllowed(fs::AnimationLevel::Reduced,
                                fs::AnimationKind::ControlFeedback));
    assert(!fs::AnimationAllowed(fs::AnimationLevel::Reduced,
                                 fs::AnimationKind::Spatial));
    assert(fs::AnimationAllowed(fs::AnimationLevel::Full,
                                fs::AnimationKind::Spatial));
    assert(!fs::AnimationAllowed(fs::AnimationLevel::Full,
                                 fs::AnimationKind::Fade, false, false));
    assert(!fs::AnimationAllowed(fs::AnimationLevel::Full,
                                 fs::AnimationKind::Fade, true, true));
    assert(fs::StepAnimationLevel(fs::AnimationLevel::Off, -1) ==
           fs::AnimationLevel::Off);
    assert(fs::StepAnimationLevel(fs::AnimationLevel::Off, 1) ==
           fs::AnimationLevel::Reduced);
    assert(fs::StepAnimationLevel(fs::AnimationLevel::Full, 1) ==
           fs::AnimationLevel::Full);

    // Malformed/edge inputs fall back to defaults without crashing.
    assert(fs::ParseSettings("").shortcut == L"Alt+Space");
    assert(fs::ParseSettings("{}").maxResults == 200);
    assert(fs::ParseSettings("{}").autoFitResultHeight);
    assert(!fs::ParseSettings("{}").clipboardHistoryEnabled);
    assert(!fs::ParseSettings("{}").fileIndexEnabled);
    assert(fs::ParseSettings(R"({"shortcut": "Alt)").shortcut == L"Alt+Space");
    // A key name inside a string value must not be mistaken for the key
    // (the old substring scanner got this wrong).
    const auto tricky = fs::ParseSettings(R"({"shortcut": "\"recentApps\": [\"fake\"]"})");
    assert(tricky.recentApps.empty());

    // A byte order mark does not discard the whole file.
    assert(fs::ParseSettings("\xEF\xBB\xBF{\"maxResults\": 120}").maxResults == 120);
    // 64-bit values keep the default when they do not fit; exactly 2^63 is
    // one past the maximum, INT64_MIN is the smallest valid value.
    assert(fs::ParseSettings(R"({"lastUpdateCheck": 9223372036854775808})")
               .lastUpdateCheck == 0);
    assert(fs::ParseSettings(R"({"lastUpdateCheck": -9223372036854775808})")
               .lastUpdateCheck == std::numeric_limits<long long>::min());
    assert(fs::ParseSettings(R"({"lastUpdateCheck": 1e400})").lastUpdateCheck == 0);
    assert(fs::ParseSettings(R"({"lastUpdateCheck": 1234567890123})")
               .lastUpdateCheck == 1234567890123LL);
    assert(fs::ParseSettings(R"({"maxResults": 2147483648})").maxResults == 200);
  }

  {
    namespace app = feathercast::app;

    app::DisplayItem command;
    {
      auto& cmd = command.MutableCommand();
      cmd.command = app::CommandKind::Settings;
      cmd.stableId = L"Settings";
    }
    assert(command.InvocationKey() == L"command:settings");
    assert(command.Key() ==
           L"cmd:" + std::to_wstring(static_cast<int>(command.CommandKindValue())));

    app::DisplayItem snippetItem;
    snippetItem.MutableSnippetPayload().snippet.keyword = L"R\u00e9sum\u00e9";
    assert(snippetItem.InvocationKey() == L"snippet:resume");
    assert(snippetItem.Key() == L"snippet:R\u00e9sum\u00e9");

    app::DisplayItem quicklink;
    quicklink.MutableApp().id = L"quicklink:D\u00f3cs";
    quicklink.MutableApp().source = L"quicklink";
    assert(quicklink.InvocationKey() == L"quicklink:docs");
    assert(quicklink.Key() == L"quicklink:D\u00f3cs");

    app::DisplayItem appItem;
    appItem.MutableApp().id = L"app:Case-Sensitive-Identity";
    assert(appItem.InvocationKey() == appItem.Key());

    // Compact PreparedField boundary bitset parity for short (<=64), overflow
    // (>64 and >128), and non-ASCII strings + sparse lowerNameOverride.
    {
      using feathercast::core::BoundaryBefore;
      using feathercast::core::BoundaryText;
      using feathercast::core::PrepareField;
      using feathercast::core::SearchFieldKind;
      const std::wstring longCamel =
          L"prefix_word_segment_0123456789_0123456789_0123456789_alphaBetaGamma"
          L"_0123456789_0123456789_deltaEpsilonZeta";
      const auto preparedField =
          PrepareField(longCamel, 1.0, SearchFieldKind::Name);
      const std::wstring expectedRaw =
          BoundaryText(longCamel, preparedField.normalized);
      assert(expectedRaw.size() == preparedField.normalized.size());
      assert(expectedRaw.size() > 100);
      for (std::size_t idx = 0; idx < expectedRaw.size(); ++idx) {
        assert(preparedField.BoundaryBeforeIndex(idx) ==
               BoundaryBefore(expectedRaw, idx));
      }

      const std::wstring accentedCamel = L"  Caf\u00e9Menu   ItemTwo  ";
      const auto accentedField =
          PrepareField(accentedCamel, 1.0, SearchFieldKind::Name);
      const std::wstring accentedRaw =
          BoundaryText(accentedCamel, accentedField.normalized);
      for (std::size_t idx = 0; idx < accentedRaw.size(); ++idx) {
        assert(accentedField.BoundaryBeforeIndex(idx) ==
               BoundaryBefore(accentedRaw, idx));
      }

      SearchItem asciiItem;
      asciiItem.id = L"ascii";
      asciiItem.name = L"Visual Studio Code";
      asciiItem.aliases = {L"vsc"};
      const auto preparedAscii = PrepareSearchItem(asciiItem);
      assert(preparedAscii.NormalizedName() == L"visual studio code");
      assert(preparedAscii.lowerNameOverride.empty());
      assert(preparedAscii.LowerName() == L"visual studio code");
      assert(preparedAscii.HasExactAlias(L"vsc"));
      assert(!preparedAscii.HasExactAlias(L"other"));

      SearchItem accentedItem;
      accentedItem.id = L"accented";
      accentedItem.name = L"Caf\u00e9";
      const auto preparedAccented = PrepareSearchItem(accentedItem);
      assert(preparedAccented.NormalizedName() == L"cafe");
      assert(preparedAccented.LowerName() == L"caf\u00e9");
    }

    app::AliasTarget target{L"settings", L"command:settings", L"prefs"};
    app::ActionTarget actionTarget = target;
    assert(std::get<app::AliasTarget>(actionTarget).invocationKey ==
           L"command:settings");
  }

  {
    namespace fd = feathercast::discovery;

    assert(fd::ShouldSkipName(L"Uninstall Foo"));
    assert(fd::ShouldSkipName(L"Hilfe zu X"));
    assert(!fd::ShouldSkipName(L"Notepad"));
    assert(fd::NameKey(L"Foo.lnk") == L"foo");
    assert(fd::CleanName(L"  Bar.lnk ") == L"Bar");
    assert(fd::BaseNameNoExt(L"C:\\Tools\\wt.exe") == L"wt");
    assert(fd::IsSystemEssentialName(L"Windows Terminal"));
    assert(!fd::IsSystemEssentialName(L"Notepad"));

    const auto unique = fd::UniqueKeywords({L"Visual Studio", L"visual x", L"a"});
    assert(unique == (std::vector<std::wstring>{L"visual", L"studio"}));  // dedup + drop 1-char words

    const auto terminalKeywords = fd::KeywordsFor(L"Windows Terminal", L"C:\\wt.exe", L"");
    const auto has = [&](const wchar_t* word) {
      return std::find(terminalKeywords.begin(), terminalKeywords.end(), word) != terminalKeywords.end();
    };
    assert(has(L"wt") && has(L"shell") && has(L"terminal"));

    // Test ShouldMergeApps and MergeAppEntries
    feathercast::app::AppEntry shortcutApp;
    shortcutApp.id = L"C:\\Users\\User\\AppData\\Roaming\\Microsoft\\Windows\\Start Menu\\Programs\\Discord.lnk";
    shortcutApp.name = L"Discord";
    shortcutApp.targetPath = L"C:\\Users\\User\\AppData\\Local\\Discord\\app-1.0.9000\\Discord.exe";
    shortcutApp.launchType = feathercast::app::LaunchType::Shortcut;
    shortcutApp.launchTarget = shortcutApp.id;
    shortcutApp.source = L"shortcut";
    shortcutApp.adminSupported = true;

    feathercast::app::AppEntry appsFolderApp;
    appsFolderApp.id = L"start:com.squirrel.Discord.Discord";
    appsFolderApp.name = L"Discord";
    appsFolderApp.appUserModelId = L"com.squirrel.Discord.Discord";
    appsFolderApp.launchType = feathercast::app::LaunchType::AppsFolder;
    appsFolderApp.launchTarget = L"com.squirrel.Discord.Discord";
    appsFolderApp.source = L"start";
    appsFolderApp.adminSupported = false;

    // Same name, AppsFolder lacks targetPath -> must merge
    assert(fd::ShouldMergeApps(shortcutApp, appsFolderApp));
    assert(fd::ShouldMergeApps(appsFolderApp, shortcutApp));

    // When merging AppsFolder into Shortcut, preserve shortcut launchType and add AUMID
    auto mergedA = shortcutApp;
    fd::MergeAppEntries(mergedA, appsFolderApp);
    assert(mergedA.name == L"Discord");
    assert(mergedA.launchType == feathercast::app::LaunchType::Shortcut);
    assert(mergedA.targetPath == shortcutApp.targetPath);
    assert(mergedA.appUserModelId == L"com.squirrel.Discord.Discord");
    assert(mergedA.adminSupported == true);
    assert(fd::AdminRouteFor(mergedA) == fd::AdminLaunchRoute::Direct);

    // When merging Shortcut into AppsFolder, upgrade launchType to Shortcut and keep AUMID
    auto mergedB = appsFolderApp;
    fd::MergeAppEntries(mergedB, shortcutApp);
    assert(mergedB.name == L"Discord");
    assert(mergedB.launchType == feathercast::app::LaunchType::Shortcut);
    assert(mergedB.targetPath == shortcutApp.targetPath);
    assert(mergedB.appUserModelId == L"com.squirrel.Discord.Discord");
    assert(mergedB.adminSupported == true);
    assert(fd::AdminRouteFor(mergedB) == fd::AdminLaunchRoute::Direct);

    auto protocolGame = shortcutApp;
    protocolGame.isGame = true;
    protocolGame.launchType = feathercast::app::LaunchType::Shell;
    protocolGame.launchTarget = L"steam://rungameid/123";
    protocolGame.adminSupported = true;
    auto mergedGame = shortcutApp;
    fd::MergeAppEntries(mergedGame, protocolGame);
    assert(mergedGame.launchType == feathercast::app::LaunchType::Shell);
    assert(fd::AdminRouteFor(mergedGame) ==
           fd::AdminLaunchRoute::Unsupported);

    // Desktop shortcut and Start Menu shortcut pointing to same executable
    feathercast::app::AppEntry desktopApp;
    desktopApp.id = L"C:\\Users\\User\\Desktop\\Discord.lnk";
    desktopApp.name = L"Discord";
    desktopApp.targetPath = L"c:/users/user/appdata/local/discord/app-1.0.9000/discord.exe";
    desktopApp.launchType = feathercast::app::LaunchType::Shortcut;
    desktopApp.launchTarget = desktopApp.id;
    desktopApp.source = L"shortcut";
    assert(fd::ShouldMergeApps(shortcutApp, desktopApp));

    // Two apps with same name but DIFFERENT target executables (e.g. Unity versions) must NOT merge
    feathercast::app::AppEntry unity1;
    unity1.id = L"C:\\Shortcuts\\Unity1.lnk";
    unity1.name = L"Unity";
    unity1.targetPath = L"C:\\Program Files\\Unity\\6000.4\\Editor\\Unity.exe";

    feathercast::app::AppEntry unity2;
    unity2.id = L"C:\\Shortcuts\\Unity2.lnk";
    unity2.name = L"Unity";
    unity2.targetPath = L"C:\\Program Files\\Unity\\6000.6\\Editor\\Unity.exe";

    assert(!fd::ShouldMergeApps(unity1, unity2));

    // App with unexpanded %windir% target and expanded target must match
    feathercast::app::AppEntry rawWindirApp;
    rawWindirApp.id = L"C:\\Shortcuts\\Magnify.lnk";
    rawWindirApp.name = L"Magnify";
    rawWindirApp.targetPath = L"%windir%\\system32\\magnify.exe";

    feathercast::app::AppEntry expandedWindirApp;
    expandedWindirApp.id = L"start:{1AC14E77-02E7-4E5D-B744-2EB1AE5198B7}\\magnify.exe";
    expandedWindirApp.name = L"Magnifier";
    wchar_t winDir[MAX_PATH]{};
    GetWindowsDirectoryW(winDir, MAX_PATH);
    expandedWindirApp.targetPath = std::wstring(winDir) + L"\\system32\\magnify.exe";

    assert(fd::ShouldMergeApps(rawWindirApp, expandedWindirApp));

    // StripCopySuffix & CleanName tests
    assert(fd::CleanName(L"Developer Command Prompt for VS (2)") == L"Developer Command Prompt for VS");
    assert(fd::CleanName(L"x64 Native Tools Command Prompt for VS (2).lnk") == L"x64 Native Tools Command Prompt for VS");
    assert(fd::CleanName(L"App - Copy.lnk") == L"App");
    assert(fd::CleanName(L"App - Kopie.lnk") == L"App");
    assert(fd::CleanName(L"App - Kopie (2).lnk") == L"App");
    assert(fd::CleanName(L"Python 3.14 (64-bit)") == L"Python 3.14 (64-bit)");
    assert(fd::CleanName(L"PowerShell 7 (x64)") == L"PowerShell 7 (x64)");

    // DisambiguateShortcutName tests
    assert(fd::DisambiguateShortcutName(L"Unity", L"C:\\Programs\\Unity 6000.4.4f1\\Unity.lnk") == L"Unity 6000.4.4f1");
    assert(fd::DisambiguateShortcutName(L"Report a Problem with Unity", L"C:\\Programs\\Unity 6000.4.4f1\\Report a Problem with Unity.lnk") == L"Report a Problem with Unity (Unity 6000.4.4f1)");
    assert(fd::DisambiguateShortcutName(L"Discord", L"C:\\Programs\\Discord\\Discord.lnk") == L"Discord");
    assert(fd::DisambiguateShortcutName(L"Python 3.14 (64-bit)", L"C:\\Programs\\Python 3.14\\Python 3.14 (64-bit).lnk") == L"Python 3.14 (64-bit)");

    // IsHostExecutable tests
    assert(fd::IsHostExecutable(L"C:\\Windows\\System32\\cmd.exe"));
    assert(fd::IsHostExecutable(L"powershell.exe"));
    assert(fd::IsHostExecutable(L"C:\\Windows\\SysWOW64\\msiexec.exe"));
    assert(!fd::IsHostExecutable(L"C:\\Program Files\\Discord\\Discord.exe"));
    assert(!fd::IsHostExecutable(L"C:\\Program Files\\Unity\\Editor\\Unity.exe"));
    assert(fd::SupportsAdminLaunchTarget(L"C:\\Program Files\\Demo\\Demo.exe"));
    assert(fd::SupportsAdminLaunchTarget(L"C:\\ProgramData\\Demo\\Demo.lnk"));
    assert(!fd::SupportsAdminLaunchTarget(L"C:\\Users\\User\\Desktop\\notes.txt"));
    assert(!fd::SupportsAdminLaunchTarget(L"https://example.com/demo.exe"));
    feathercast::app::AppEntry directApp;
    directApp.launchType = feathercast::app::LaunchType::Exe;
    directApp.launchTarget = L"C:\\Apps\\Demo.exe";
    assert(fd::AdminRouteFor(directApp) == fd::AdminLaunchRoute::Direct);
    directApp.launchTarget = L"uplay://launch/123";
    assert(fd::AdminRouteFor(directApp) ==
           fd::AdminLaunchRoute::Unsupported);
    feathercast::app::AppEntry storeApp;
    storeApp.launchType = feathercast::app::LaunchType::AppsFolder;
    storeApp.launchTarget = L"Publisher.App!Main";
    assert(fd::AdminRouteFor(storeApp) ==
           fd::AdminLaunchRoute::AppsFolder);

    // Host executables with different names must NOT merge
    feathercast::app::AppEntry cmdApp1;
    cmdApp1.id = L"C:\\Shortcuts\\Prompt1.lnk";
    cmdApp1.name = L"Developer Command Prompt for VS";
    cmdApp1.targetPath = L"C:\\Windows\\System32\\cmd.exe";

    feathercast::app::AppEntry cmdApp2;
    cmdApp2.id = L"C:\\Shortcuts\\Prompt2.lnk";
    cmdApp2.name = L"Node.js command prompt";
    cmdApp2.targetPath = L"C:\\Windows\\System32\\cmd.exe";

    assert(!fd::ShouldMergeApps(cmdApp1, cmdApp2));

    // Host executables with same clean name DO merge (e.g. duplicate (2) shortcut)
    feathercast::app::AppEntry cmdAppCopy;
    cmdAppCopy.id = L"C:\\Shortcuts\\PromptCopy.lnk";
    cmdAppCopy.name = fd::CleanName(L"Developer Command Prompt for VS (2)");
    cmdAppCopy.targetPath = L"C:\\Windows\\System32\\cmd.exe";

    assert(fd::ShouldMergeApps(cmdApp1, cmdAppCopy));

    // One launcher executable starts many games; only the same arguments
    // describe the same game.
    feathercast::app::AppEntry launcherGameA;
    launcherGameA.id = L"C:\\Shortcuts\\Alpha.lnk";
    launcherGameA.name = L"Alpha";
    launcherGameA.launchTarget = L"C:\\Launcher\\launcher.exe";
    launcherGameA.args = L"-applaunch 1";
    feathercast::app::AppEntry launcherGameB = launcherGameA;
    launcherGameB.id = L"C:\\Shortcuts\\Beta.lnk";
    launcherGameB.name = L"Beta";
    launcherGameB.args = L"-applaunch 2";
    assert(!fd::ShouldMergeApps(launcherGameA, launcherGameB));
    launcherGameB.args = launcherGameA.args;
    assert(fd::ShouldMergeApps(launcherGameA, launcherGameB));

    // Same name, different install folders: two separate copies of a game.
    feathercast::app::AppEntry installA;
    installA.id = L"game:steam:1";
    installA.name = L"Frontier";
    installA.isGame = true;
    installA.path = L"C:\\Games\\Frontier";
    feathercast::app::AppEntry installB = installA;
    installB.id = L"game:epic:1";
    installB.path = L"D:\\Games\\Frontier";
    assert(!fd::ShouldMergeApps(installA, installB));
    installB.path = L"c:/games/frontier/";
    assert(fd::ShouldMergeApps(installA, installB));

    // A shortcut that shares the name of a game merges only when it starts
    // an executable inside the install folder or goes through a launcher.
    feathercast::app::AppEntry gameShortcut;
    gameShortcut.id = L"C:\\Shortcuts\\Frontier.lnk";
    gameShortcut.name = L"Frontier";
    gameShortcut.targetPath = L"C:\\Games\\Frontier\\Bin\\Frontier.exe";
    assert(fd::ShouldMergeApps(installA, gameShortcut));
    assert(fd::ShouldMergeApps(gameShortcut, installA));
    // "Frontier Tools" is a sibling folder, not inside the install.
    gameShortcut.targetPath = L"C:\\Games\\Frontier Tools\\Frontier.exe";
    assert(!fd::ShouldMergeApps(installA, gameShortcut));
    gameShortcut.targetPath = L"C:\\Elsewhere\\Frontier.exe";
    assert(!fd::ShouldMergeApps(installA, gameShortcut));
    gameShortcut.targetPath = L"C:\\Launcher\\launcher.exe";
    gameShortcut.args = L"launch://frontier";
    assert(fd::ShouldMergeApps(installA, gameShortcut));
    gameShortcut.targetPath.clear();
    gameShortcut.args.clear();
    assert(fd::ShouldMergeApps(installA, gameShortcut));
  }

  {
    ShortcutRecorder recorder;
    AssertRecordingPending(recorder.Handle(VK_MENU, true, false));
    AssertRecorded(recorder.Handle(VK_SPACE, true, false), L"Alt+Space");
  }

  {
    const auto altSpaceHotKey = ToHotKeySpec(ParseShortcut(L"Alt+Space"));
    assert(altSpaceHotKey.supported);
    assert(altSpaceHotKey.vk == VK_SPACE);
    assert((altSpaceHotKey.modifiers & MOD_ALT) != 0);
    assert((altSpaceHotKey.modifiers & MOD_CONTROL) == 0);
    assert((altSpaceHotKey.modifiers & 0x4000) != 0);

    const auto controlAltKHotKey = ToHotKeySpec(ParseShortcut(L"Control+Alt+K"));
    assert(controlAltKHotKey.supported);
    assert(controlAltKHotKey.vk == L'K');
    assert((controlAltKHotKey.modifiers & MOD_CONTROL) != 0);
    assert((controlAltKHotKey.modifiers & MOD_ALT) != 0);

    // The broker may intercept a lone Win key only for a connected launcher
    // whose selected shortcut is the bare Windows key.
    for (const auto* shortcutText : {L"Super", L"Super+Space", L"Alt+Space", L"none"}) {
      const bool enabled = feathercast::shortcut::IsExclusiveWinShortcut(ParseShortcut(shortcutText));
      assert(feathercast::input_broker::ShouldHandleWinKey(true, enabled) ==
             (std::wstring_view(shortcutText) == L"Super"));
      assert(!feathercast::input_broker::ShouldHandleWinKey(false, enabled));
    }

    // Well-known Windows-owned Win chords are rejected up front; Win+Space and
    // chords with extra modifiers remain assignable.
    for (const auto* reserved :
         {L"Win+D", L"Super+E", L"Win+L", L"Win+R", L"Win+I", L"Win+S",
          L"Win+V", L"Win+X", L"Win+A", L"Win+N", L"Win+Tab", L"Win+1",
          L"Win+0"}) {
      assert(feathercast::shortcut::IsReservedWindowsShortcut(
          ParseShortcut(reserved)));
    }
    for (const auto* allowed :
         {L"Win+Space", L"Win+Shift+D", L"Ctrl+Win+L", L"Alt+D", L"Alt+Space",
          L"Super", L"Print Screen", L"none", L"Win+K"}) {
      assert(!feathercast::shortcut::IsReservedWindowsShortcut(
          ParseShortcut(allowed)));
    }

    assert(!ToHotKeySpec(ParseShortcut(L"Super")).supported);
    assert(!ToHotKeySpec(ParseShortcut(L"Super+Space")).supported);
    assert(!ToHotKeySpec(ParseShortcut(L"none")).supported);

    assert(!ShouldHandleInLowLevelHook(ParseShortcut(L"Alt+Space"), true));
    assert(ShouldHandleInLowLevelHook(ParseShortcut(L"Alt+Space"), false));
    assert(ShouldHandleInLowLevelHook(ParseShortcut(L"Super"), false));
    assert(ShouldHandleInLowLevelHook(ParseShortcut(L"Super"), true));
    assert(ShouldHandleInLowLevelHook(ParseShortcut(L"Super+Space"), true));
    assert(ShouldHandleInLowLevelHook(ParseShortcut(L"Super+Space"), false));
    assert(ShouldHandleInLowLevelHook(ParseShortcut(L"Alt"), true));
    assert(!ShouldHandleInLowLevelHook(ParseShortcut(L"none"), false));
  }

  {
    const auto printScreen = ParseShortcut(L"Print Screen");
    assert(printScreen.valid);
    assert(printScreen.vk == VK_SNAPSHOT);
    assert(printScreen.display == L"Print Screen");
    assert(!ToHotKeySpec(printScreen).supported);
    assert(ShouldHandleInLowLevelHook(printScreen, false));

    ShortcutRecorder recorder;
    AssertRecorded(recorder.Handle(VK_SNAPSHOT, true, false),
                   L"Print Screen");

    const auto controlPrintScreen = ParseShortcut(L"Control+Print Screen");
    assert(controlPrintScreen.valid);
    assert(controlPrintScreen.ctrl);
    assert(controlPrintScreen.vk == VK_SNAPSHOT);
    assert(ToHotKeySpec(controlPrintScreen).supported);
  }

  {
    ShortcutRecorder recorder;
    AssertRecordingPending(recorder.Handle(VK_CONTROL, true, false));
    AssertRecorded(recorder.Handle(VK_SPACE, true, false), L"Control+Space");
  }

  {
    ShortcutRecorder recorder;
    AssertRecordingPending(recorder.Handle(VK_CONTROL, true, false));
    AssertRecordingPending(recorder.Handle(VK_MENU, true, false));
    AssertRecorded(recorder.Handle(L'K', true, false), L"Control+Alt+K");
  }

  {
    ShortcutRecorder recorder;
    AssertRecordingPending(recorder.Handle(VK_LWIN, true, false));
    AssertRecorded(recorder.Handle(VK_SPACE, true, false), L"Super+Space");
  }

  {
    ShortcutRecorder recorder;
    AssertRecordingPending(recorder.Handle(VK_LWIN, true, false));
    AssertRecorded(recorder.Handle(VK_LWIN, false, true), L"Super");
  }

  {
    ShortcutRecorder recorder;
    AssertRecordingCanceled(recorder.Handle(VK_ESCAPE, true, false));
    AssertRecordingPending(recorder.Handle(VK_MENU, true, false));
    AssertRecorded(recorder.Handle(VK_MENU, false, true), L"Alt");
  }

  {
    ShortcutRecorder recorder;
    AssertRecordingPending(recorder.Handle(L'K', true, false));
    AssertRecordingPending(recorder.Handle(VK_CAPITAL, true, false));
  }

  {
    ShortcutRecorder recorder;
    AssertRecordingPending(recorder.Handle(VK_MENU, true, false));
    AssertRecordingPending(recorder.Handle(VK_CAPITAL, true, false));
    AssertRecordingPending(recorder.Handle(VK_MENU, false, true));
  }

  {
    const auto super = ParseShortcut(L"Super");
    ShortcutRuntime runtime;
    const auto firstDown = runtime.Handle(
        super, VK_LWIN, true, false, Mods(false, false, false, true));
    assert(firstDown.consume);
    assert(!firstDown.toggle);
    assert(!firstDown.suppressWinStart);
    assert(!firstDown.deferToggleUntilWinRelease);
    assert(!firstDown.replayKey);

    const auto repeat = runtime.Handle(
        super, VK_LWIN, true, false, Mods(false, false, false, true));
    assert(repeat.consume);
    assert(!repeat.toggle);
    assert(!repeat.replayKey);

    const auto release = runtime.Handle(super, VK_LWIN, false, true, Mods());
    assert(release.consume);
    assert(release.toggle);
    assert(!release.suppressWinStart);
    assert(release.deferToggleUntilWinRelease);
    const auto strayRelease = runtime.Handle(super, VK_LWIN, false, true, Mods());
    AssertPassOnly(strayRelease);

    const auto reopenDown = runtime.Handle(
        super, VK_LWIN, true, false, Mods(false, false, false, true));
    assert(reopenDown.consume);
    assert(!reopenDown.toggle);
    assert(!reopenDown.suppressWinStart);
    assert(!reopenDown.deferToggleUntilWinRelease);
    const auto reopenRelease = runtime.Handle(super, VK_LWIN, false, true, Mods());
    assert(reopenRelease.consume);
    assert(reopenRelease.toggle);
    assert(!reopenRelease.suppressWinStart);
    assert(reopenRelease.deferToggleUntilWinRelease);
  }

  {
    const auto super = ParseShortcut(L"Super");
    ShortcutRuntime runtime;
    const auto firstDown = runtime.Handle(
        super, VK_RWIN, true, false, Mods(false, false, false, true));
    assert(firstDown.consume);
    assert(!firstDown.toggle);
    assert(!firstDown.suppressWinStart);
    assert(!firstDown.deferToggleUntilWinRelease);
    const auto release = runtime.Handle(super, VK_RWIN, false, true, Mods());
    assert(release.consume);
    assert(release.toggle);
    assert(!release.suppressWinStart);
    assert(release.deferToggleUntilWinRelease);
  }

  {
    const auto super = ParseShortcut(L"Super");
    ShortcutRuntime runtime;
    const auto winDown = runtime.Handle(
        super, VK_LWIN, true, false, Mods(false, false, false, true));
    assert(winDown.consume);
    assert(!winDown.toggle);
    assert(!winDown.suppressWinStart);
    const auto chordDown = runtime.Handle(
        super, VK_LEFT, true, false, Mods(false, false, false, true));
    assert(chordDown.consume);
    assert(chordDown.replayKey);
    assert(chordDown.replayWinKeyDown);
    assert(chordDown.replayWinVk == VK_LWIN);
    const auto chordUp = runtime.Handle(
        super, VK_LEFT, false, true, Mods(false, false, false, true));
    assert(chordUp.consume);
    assert(chordUp.replayKey);
    assert(!chordUp.replayWinKeyDown);
    const auto winUp = runtime.Handle(super, VK_LWIN, false, true, Mods());
    assert(winUp.consume);
    assert(winUp.replayKey);
    assert(!winUp.toggle);
  }

  {
    const auto superSpace = ParseShortcut(L"Super+Space");
    ShortcutRuntime runtime;
    AssertPassOnly(runtime.Handle(superSpace, VK_LWIN, true, false, Mods(false, false, false, true)));
    const auto open = runtime.Handle(superSpace, VK_SPACE, true, false, Mods(false, false, false, true));
    assert(open.consume);
    assert(open.toggle);
    assert(open.suppressWinStart);
    const auto repeat = runtime.Handle(superSpace, VK_SPACE, true, false, Mods(false, false, false, true));
    assert(repeat.consume);
    assert(!repeat.toggle);
    const auto release = runtime.Handle(superSpace, VK_SPACE, false, true, Mods(false, false, false, true));
    assert(release.consume);
    assert(!release.toggle);
    assert(!release.suppressWinStart);
    assert(!release.deferToggleUntilWinRelease);
  }

  {
    const auto altSpace = ParseShortcut(L"Alt+Space");
    ShortcutRuntime runtime;
    const auto open = runtime.Handle(altSpace, VK_SPACE, true, false, Mods(false, true));
    assert(open.consume);
    assert(open.toggle);
    const auto altSpaceRelease = runtime.Handle(altSpace, VK_SPACE, false, true, Mods(false, true));
    assert(altSpaceRelease.consume);
    assert(!altSpaceRelease.toggle);

    AssertPassOnly(runtime.Handle(altSpace, VK_RETURN, true, false, Mods(false, true)));

    const auto controlSpace = ParseShortcut(L"Control+Space");
    ShortcutRuntime controlRuntime;
    const auto controlOpen = controlRuntime.Handle(controlSpace, VK_SPACE, true, false, Mods(true));
    assert(controlOpen.consume);
    assert(controlOpen.toggle);
    const auto controlRelease = controlRuntime.Handle(controlSpace, VK_SPACE, false, true, Mods(true));
    assert(controlRelease.consume);
    assert(!controlRelease.toggle);

    const auto alt = ParseShortcut(L"Alt");
    ShortcutRuntime altRuntime;
    AssertPassOnly(altRuntime.Handle(alt, VK_MENU, true, false, Mods(false, true)));
    const auto altRelease = altRuntime.Handle(alt, VK_MENU, false, true, Mods());
    assert(!altRelease.consume);
    assert(altRelease.toggle);
    assert(!altRelease.suppressWinStart);
    assert(!altRelease.deferToggleUntilWinRelease);
  }

  return 0;
}

// --- UI review fixes: strict shortcut parsing and surrogate-safe editing ---
// These run from a static initializer so they stay independent of main().

namespace {

void TestStrictShortcutParsing() {
  using feathercast::shortcut::ShortcutSpec;

  // Formats produced by the recorder and the settings defaults stay valid.
  struct Valid {
    const wchar_t* text;
    const wchar_t* display;
  };
  for (const auto& sample : {
           Valid{L"Alt+Space", L"Alt+Space"},
           Valid{L"Control+Alt+K", L"Control+Alt+K"},
           Valid{L"ctrl+shift+1", L"Control+Shift+1"},
           Valid{L" Ctrl + Alt + Space ", L"Control+Alt+Space"},
           Valid{L"Win+F12", L"Super+F12"},
           Valid{L"Control+Print Screen", L"Control+Print Screen"},
           Valid{L"Print Screen", L"Print Screen"},
           Valid{L"Super", L"Super"},
           Valid{L"Control+Plus", L"Control+Plus"},
           Valid{L"Alt+F1", L"Alt+F1"},
       }) {
    const ShortcutSpec spec = ParseShortcut(sample.text);
    assert(spec.valid);
    assert(spec.display == sample.display);
  }
  const auto controlAltK = ParseShortcut(L"Control+Alt+K");
  assert(controlAltK.ctrl && controlAltK.alt && !controlAltK.shift &&
         !controlAltK.win && controlAltK.vk == L'K');
  assert(!ParseShortcut(L"none").valid);
  assert(ParseShortcut(L"").display == L"none");

  // Unknown tokens, duplicate modifiers, empty segments, several keys,
  // modifiers after the key and lax key names are rejected.
  for (const auto* text : {
           L"Ctrl+Foo+K", L"Ctrl+Ctrl+K", L"Control+Ctrl+K", L"Ctrl++",
           L"Ctrl+", L"+K", L"Ctrl++K", L"Ctrl+K+J", L"Ctrl+K+Alt",
           L"Ctrl+K extra", L"Ctrl+F1x", L"Ctrl+F01", L"Ctrl+F13",
           L"Ctrl+F0", L"Ctrl+Alt", L"K", L"F5", L"Space", L"Hyper+K",
       }) {
    const ShortcutSpec spec = ParseShortcut(text);
    assert(!spec.valid);
    assert(spec.vk == 0 && !spec.singleModifier);
    assert(!spec.ctrl && !spec.alt && !spec.shift && !spec.win);
  }
  assert(ParseShortcut(L" Ctrl+Foo+K ").display == L"Ctrl+Foo+K");
}

void TestSurrogateSafeEditing() {
  namespace text_edit = feathercast::text_edit;
  const std::wstring pair = L"a\U0001F600b";
  assert(text_edit::SplitsSurrogatePair(pair, 2));
  assert(!text_edit::SplitsSurrogatePair(pair, 1));
  assert(!text_edit::SplitsSurrogatePair(pair, 3));
  assert(text_edit::SnapToCodePoint(pair, 2) == 1);
  assert(text_edit::SnapToCodePoint(pair, 3) == 3);
  assert(text_edit::SnapToCodePoint(pair, 99) == pair.size());
  assert(text_edit::ClipToCodePoints(pair, 2) == 1);
  assert(text_edit::ClipToCodePoints(pair, 3) == 3);
  assert(text_edit::ClipToCodePoints(pair, 99) == pair.size());

  // Double-click selects the word under the pointer, or a whitespace run.
  const std::wstring words = L"open  chrome now";
  assert((text_edit::WordBoundsAt(words, 1) == std::pair<size_t, size_t>{0, 4}));
  assert((text_edit::WordBoundsAt(words, 4) == std::pair<size_t, size_t>{4, 6}));
  assert((text_edit::WordBoundsAt(words, 8) == std::pair<size_t, size_t>{6, 12}));
  assert((text_edit::WordBoundsAt(words, words.size()) == std::pair<size_t, size_t>{13, 16}));
  assert((text_edit::WordBoundsAt(L"", 0) == std::pair<size_t, size_t>{0, 0}));
  assert((text_edit::WordBoundsAt(pair, 1) == std::pair<size_t, size_t>{0, pair.size()}));

  // Backspace and Delete from inside a pair remove the whole pair.
  std::wstring text = pair;
  size_t position = 2;
  assert(text_edit::ErasePrevious(text, position));
  assert(text == L"ab" && position == 1);
  text = pair;
  position = 2;
  assert(text_edit::EraseNext(text, position));
  assert(text == L"ab" && position == 1);

  // Ordinary positions keep their behavior.
  text = pair;
  position = 1;
  assert(text_edit::EraseNext(text, position));
  assert(text == L"ab" && position == 1);
  text = pair;
  position = 0;
  assert(!text_edit::ErasePrevious(text, position));
  position = text.size();
  assert(!text_edit::EraseNext(text, position));
  assert(text == pair);
}

const bool kUiReviewTestsRan =
    (TestStrictShortcutParsing(), TestSurrogateSafeEditing(), true);

}  // namespace
