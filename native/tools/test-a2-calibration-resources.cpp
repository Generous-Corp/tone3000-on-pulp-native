#include "../src/A2CalibrationResources.hpp"

#include <iostream>

namespace {
using Kind = t3k::A2CalibrationKind;
using Status = t3k::A2CalibrationResourceStatus;
using t3k::loadA2CalibrationResource;
}

#if defined(__APPLE__)
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <spawn.h>
#include <stdexcept>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <sys/wait.h>
#include <utility>

namespace {

bool matches(const t3k::A2CalibrationResource& result, std::string_view expected) {
  return result.status == Status::Loaded && result.bytes.size() == expected.size() &&
         std::memcmp(result.bytes.data(), expected.data(), expected.size()) == 0;
}

} // namespace
#endif

#if defined(__APPLE__) && defined(T3K_A2_CALIBRATION_TEST_MODULE)

// Compile this source as a Mach-O MODULE with the above definition for the
// hosted image fixture. Each image calls its own internal-linkage loader.
extern "C" __attribute__((visibility("default"))) bool t3kA2CalibrationTestProbe(const char* expected) {
  const auto result = loadA2CalibrationResource(Kind::Lite);
  if (expected && std::string_view(expected) == "expect-unreadable")
    return result.status == Status::Unreadable && result.bytes.empty();
  return expected ? matches(result, expected) : result.status == Status::Absent && result.bytes.empty();
}

#elif defined(__APPLE__)

namespace {
namespace fs = std::filesystem;
namespace detail = t3k::a2_calibration_detail;
using namespace std::string_view_literals;

constexpr auto model = "Mac16,1"sv;
constexpr auto build = "26A100"sv;
constexpr auto liteName = "Mac16,1-26A100-lite.json";
constexpr auto fullName = "Mac16,1-26A100-full.json";
constexpr auto liteBytes = "{\"tier\":\"lite\"}\n\0\xff"sv;
constexpr auto fullBytes = "{\"tier\":\"full\"}\r\n"sv;
constexpr auto hostBytes = "{\"image\":\"host\"}";
constexpr auto moduleBytes = "{\"image\":\"plugin\"}";

int checks = 0, failures = 0;

void check(bool passed, std::string_view label) {
  ++checks;
  if (passed) return;
  ++failures;
  std::cerr << "Failed: " << label << '\n';
}

void expect(const t3k::A2CalibrationResource& result, Status status, std::string_view label) {
  check(result.status == status && result.bytes.empty() && result.recordId.empty(), label);
}

class TempDirectory {
public:
  TempDirectory() {
    auto pattern = (fs::canonical(fs::temp_directory_path()) / "t3k-a2-resources.XXXXXX").string();
    if (!::mkdtemp(pattern.data())) throw std::runtime_error("mkdtemp failed");
    path = std::move(pattern);
  }
  ~TempDirectory() {
    std::error_code error;
    fs::remove_all(path, error);
  }
  fs::path path;
};

void write(const fs::path& path, std::string_view bytes) {
  std::ofstream output;
  output.exceptions(std::ios::failbit | std::ios::badbit);
  output.open(path, std::ios::binary);
  output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
  output.close();
}

struct Bundle {
  fs::path root;
  fs::path resources = root / "Contents/Resources/A2Calibration";
  fs::path binary = root / "Contents/MacOS" / detail::executableName;

  void create() const {
    fs::create_directories(resources);
    fs::create_directories(binary.parent_path());
    write(binary, "fixture image");
  }

  t3k::A2CalibrationResource load(Kind kind = Kind::Lite, std::string_view hw = model,
                                  std::string_view os = build) const {
    struct stat entry{};
    if (::lstat(binary.c_str(), &entry) != 0) return {};
    return detail::loadForImage(binary.native(), hw, os, kind,
                                {static_cast<std::uint32_t>(entry.st_dev), entry.st_ino});
  }
};

void testExactKey(const fs::path& root) {
  for (const auto extension : {".app", ".component", ".clap", ".vst3", ".aaxplugin"}) {
    const Bundle bundle{root / (std::string("Preview") + extension)};
    bundle.create();
    write(bundle.resources / liteName, liteBytes);
    write(bundle.resources / fullName, fullBytes);
    const auto lite = bundle.load();
    const auto full = bundle.load(Kind::Full);
    check(matches(lite, liteBytes) && lite.recordId == liteName, std::string(extension) + " exact Lite bytes and ID");
    check(matches(full, fullBytes) && full.recordId == fullName, std::string(extension) + " exact Full bytes and ID");
    expect(bundle.load(Kind::Lite, "Mac16,2"), Status::Absent, "different hardware");
    expect(bundle.load(Kind::Lite, "Mac16,1", "26A101"), Status::Absent, "different OS build");
    fs::remove(bundle.resources / liteName);
    expect(bundle.load(), Status::Absent, "missing Lite with Full present");
    fs::remove(bundle.resources / fullName);
    expect(bundle.load(Kind::Full), Status::Absent, "missing file in empty calibration directory");
    fs::remove(bundle.resources);
    expect(bundle.load(), Status::Absent, "missing calibration directory");
  }

  const Bundle beta{root / "Beta.clap"};
  beta.create();
  write(beta.resources / "MacBookPro18,3-25A1234a-full.json", fullBytes);
  check(matches(beta.load(Kind::Full, "MacBookPro18,3", "25A1234a"), fullBytes), "beta OS build");
  write(beta.resources / "Mac16,1-26a100-lite.json", liteBytes);
  expect(beta.load(), Status::Absent, "differently cased build filename");
}

void testMalformed(const fs::path& root) {
  const Bundle bundle{root / "Malformed.app"};
  bundle.create();
  write(bundle.resources / liteName, liteBytes);
  struct stat original{};
  if (::stat(bundle.binary.c_str(), &original) != 0) throw std::runtime_error("fixture identity failed");
  const detail::ImageFile identity{static_cast<std::uint32_t>(original.st_dev), original.st_ino};
  check(matches(detail::loadForImage(bundle.binary.native(), model, build, Kind::Lite, identity), liteBytes),
        "malformed path control reads the exact record");
  for (const auto& path : {bundle.binary.filename().string(), bundle.binary.string() + '/',
                          bundle.binary.string() + '\0' + "ignored",
                          (bundle.root / "../Malformed.app" / "Contents/MacOS" / detail::executableName).string(),
                          bundle.root.string() + "//Contents/MacOS/" + detail::executableName,
                          bundle.root.string() + "/./Contents/MacOS/" + detail::executableName,
                          (bundle.root / "Contents/MacOS/Helper").string(),
                          (bundle.root / "Contents/Helpers" / detail::executableName).string()})
    expect(detail::loadForImage(path, model, build, Kind::Lite, identity), Status::Unreadable, "malformed image path");
  const Bundle invalidExtension{root / "Malformed.bundle"};
  invalidExtension.create();
  write(invalidExtension.resources / liteName, liteBytes);
  expect(invalidExtension.load(), Status::Unreadable, "unsupported bundle extension");
  for (const auto value : {""sv, "../Mac16,1"sv, "Mac16,1/"sv, "Mac16,1\0bad"sv, "Mac16,,1"sv, "Mac16,1 "sv})
    expect(bundle.load(Kind::Lite, value), Status::Unreadable, "malformed hardware model");
  for (const auto value : {""sv, "26A/100"sv, "26A100\0bad"sv, "26a100"sv, "26A100.."sv, "26A100-beta"sv})
    expect(bundle.load(Kind::Lite, model, value), Status::Unreadable, "malformed OS build");
  expect(bundle.load(static_cast<Kind>(-1)), Status::Unreadable, "invalid tier enum");
}

void testFileAndSymlinks(const fs::path& root) {
  const Bundle bundle{root / "Checks.component"};
  bundle.create();
  const auto record = bundle.resources / liteName;
  write(record, "");
  expect(bundle.load(), Status::Unreadable, "empty file");
  fs::resize_file(record, detail::maxBytes);
  {
    const auto result = bundle.load();
    check(result.status == Status::Loaded && result.bytes.size() == detail::maxBytes,
          "exactly 64 MiB is readable");
  }
  fs::resize_file(record, detail::maxBytes + 1);
  expect(bundle.load(), Status::Unreadable, "reject 64 MiB plus one byte");

  fs::remove(record);
  fs::create_directory(record);
  expect(bundle.load(), Status::Unreadable, "directory in place of record");
  fs::remove(record);
  if (::mkfifo(record.c_str(), 0600) != 0) throw std::runtime_error("mkfifo failed");
  expect(bundle.load(), Status::Unreadable, "FIFO in place of record");
  fs::remove(record);

  const auto external = root / "Elsewhere.json";
  write(external, liteBytes);
  fs::create_symlink(external, record);
  expect(bundle.load(), Status::Unreadable, "record symlink");
  fs::remove(record);
  fs::create_symlink(root / "nonexistent", record);
  expect(bundle.load(), Status::Unreadable, "dangling record symlink");
  fs::remove(record);
  write(record, liteBytes);

  const Bundle alias{root / "Alias.component"};
  fs::create_directory_symlink(bundle.root, alias.root);
  expect(alias.load(), Status::Unreadable, "bundle symlink");
  const auto parentAlias = root / "ParentAlias";
  fs::create_directory_symlink(bundle.root.parent_path() / "Checks.component", parentAlias);
  const Bundle descendant{bundle.root / "Nested.app"};
  descendant.create();
  write(descendant.resources / liteName, liteBytes);
  expect(Bundle{parentAlias / "Nested.app"}.load(), Status::Unreadable, "ancestor symlink");

  const auto otherResources = root / "Elsewhere";
  fs::rename(bundle.resources, otherResources);
  fs::create_directory_symlink(otherResources, bundle.resources);
  expect(bundle.load(), Status::Unreadable, "calibration directory symlink");
  fs::remove(bundle.resources);
  fs::rename(otherResources, bundle.resources);
  const auto otherImage = root / "ElsewhereBinary";
  fs::rename(bundle.binary, otherImage);
  fs::create_symlink(otherImage, bundle.binary);
  expect(bundle.load(), Status::Unreadable, "bundle executable symlink");
}

void testFileSnapshots(const fs::path& root) {
  const auto record = root / "Snapshot.json";
  const auto before = root / "Snapshot.before";
  write(record, liteBytes);
  struct stat original{}, changed{};
  if (::stat(record.c_str(), &original) != 0) throw std::runtime_error("stat fixture failed");
  fs::resize_file(record, liteBytes.size() + 1);
  check(::stat(record.c_str(), &changed) == 0 && !detail::sameFile(original, changed),
        "file snapshot detects in-place growth");
  fs::rename(record, before);
  write(record, liteBytes);
  check(::stat(record.c_str(), &changed) == 0 && !detail::sameFile(original, changed),
        "file snapshot detects same-size replacement");
}

bool runChild(const fs::path& executable, std::string mode, const fs::path& module = {}) {
  auto image = executable.string();
  auto plugin = module.string();
  char* arguments[]{image.data(), mode.data(), plugin.data(), nullptr};
  char* environment[]{nullptr};
  pid_t pid{};
  const auto spawnError = ::posix_spawn(&pid, image.c_str(), nullptr, nullptr, arguments, environment);
  if (spawnError != 0) {
    std::cerr << "posix_spawn: " << std::strerror(spawnError) << '\n';
    return false;
  }
  int status{};
  pid_t exited;
  do {
    exited = ::waitpid(pid, &status, 0);
  } while (exited < 0 && errno == EINTR);
  return exited == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

void testLoadedImages(const fs::path& root, const fs::path& self, const fs::path& module) {
  // Only hardware/build identifiers are read from the running Mac. All the
  // resource bytes and image locations used by the children are fixtures.
  detail::HostText modelStorage{}, buildStorage{};
  const auto hw = detail::sysctlText("hw.model", modelStorage);
  const auto os = detail::sysctlText("kern.osversion", buildStorage);
  if (!detail::validModel(hw) || !detail::validBuild(os)) throw std::runtime_error("unsupported test host identity");
  const auto key = std::string(hw) + '-' + std::string(os) + "-lite.json";
  check(t3k::currentA2RecordId(Kind::Lite) == key, "running Lite ID agrees with this Mac");
  check(t3k::currentA2RecordId(Kind::Full) == std::string(hw) + '-' + std::string(os) + "-full.json",
        "running Full ID agrees with this Mac");
  check(t3k::currentA2RecordId(static_cast<Kind>(99)).empty(), "invalid tier never has an ID");
  const Bundle host{root / "Host.app"}, plugin{root / "Plugin.vst3"};
  for (const auto* bundle : {&host, &plugin}) {
    fs::create_directories(bundle->resources);
    fs::create_directories(bundle->binary.parent_path());
  }
  fs::copy_file(self, host.binary);
  fs::copy_file(module, plugin.binary);
  const auto helper = host.binary.parent_path() / "Helper";
  fs::copy_file(self, helper);
  write(host.resources / key, hostBytes);
  write(plugin.resources / key, moduleBytes);
  check(runChild(helper, "--helper"), "helper process refuses its enclosing bundle's exact record");
  check(runChild(host.binary, "--host-present", plugin.binary), "loaded plugin selects its own bytes in a decoy host");
  check(runChild(host.binary, "--host-replaced", plugin.binary),
        "a loaded plugin refuses the replacement bundle at its original path");
  fs::remove(plugin.resources / key);
  check(runChild(host.binary, "--host-missing", plugin.binary), "loaded plugin never borrows the host record");
}

int probeChild(std::string_view mode, const char* module) {
  const auto local = loadA2CalibrationResource(Kind::Lite);
  if (mode == "--helper") return local.status == Status::Unreadable && local.bytes.empty() ? 0 : 1;
  if (!matches(local, hostBytes)) {
    std::cerr << "Host fixture did not read its own decoy record\n";
    return 1;
  }
  void* image = ::dlopen(module, RTLD_NOW | RTLD_LOCAL | RTLD_FIRST);
  if (!image) {
    std::cerr << "dlopen: " << ::dlerror() << '\n';
    return 1;
  }
  const auto probe = reinterpret_cast<bool (*)(const char*)>(::dlsym(image, "t3kA2CalibrationTestProbe"));
  bool passed = false;
  if (mode == "--host-replaced") {
    const auto bundle = fs::path(module).parent_path().parent_path().parent_path();
    const auto previous = bundle.parent_path() / "Previous.vst3";
    // Even a copy with the same Mach-O UUID is a different loaded object.
    fs::rename(bundle, previous);
    fs::copy(previous, bundle, fs::copy_options::recursive);
    passed = probe && probe("expect-unreadable");
    fs::rename(bundle, bundle.parent_path() / "Replacement.vst3");
    fs::rename(previous, bundle);
  } else {
    passed = probe && probe(mode == "--host-present" ? moduleBytes : nullptr);
  }
  ::dlclose(image);
  return passed ? 0 : 1;
}

} // namespace

// The single argument is the governed MODULE target from the same source.
int main(int argc, char** argv) {
  if (argc == 3) {
    const std::string_view mode(argv[1]);
    if (mode == "--helper" || mode == "--host-present" || mode == "--host-missing" || mode == "--host-replaced")
      return probeChild(mode, argv[2]);
  }
  if (argc != 2) {
    std::cerr << "Usage: test-a2-calibration-resources <test-module>\n";
    return 1;
  }
  try {
    const TempDirectory fixtures;
    testExactKey(fixtures.path);
    testMalformed(fixtures.path);
    testFileAndSymlinks(fixtures.path);
    testFileSnapshots(fixtures.path);
    testLoadedImages(fixtures.path, fs::canonical(argv[0]), fs::canonical(argv[1]));
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
  std::cout << checks - failures << '/' << checks << " calibration resource checks passed\n";
  return failures != 0;
}

#else

int main() {
  for (const auto kind : {Kind::Lite, Kind::Full}) {
    const auto result = loadA2CalibrationResource(kind);
    if (result.status != Status::Unreadable || !result.bytes.empty() || !result.recordId.empty() ||
        !t3k::currentA2RecordId(kind).empty()) return 1;
  }
  std::cout << "Non-Apple calibration resource fallback passed for both tiers\n";
}

#endif
