#include <catch2/catch_test_macros.hpp>

#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QString>

#include <cstring>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>

#include "Version.h"

namespace {

std::string readWholeFile(const char* path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return {};
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

// The project version, read from the `project(VikiCAD VERSION x.y.z ...)` block of
// the top-level CMakeLists.txt AT TEST TIME. This is the whole point: the binary
// must answer what the source declares, so no constant can drift again.
std::string cmakeProjectVersion()
{
    const std::string text = readWholeFile(VIKICAD_CMAKE_LISTS);
    static const std::regex re(R"(project\s*\([^)]*?VERSION\s+([0-9]+\.[0-9]+\.[0-9]+))",
                               std::regex::icase);
    std::smatch m;
    if (std::regex_search(text, m, re))
        return m[1].str();
    return {};
}

} // namespace

TEST_CASE("version strings are non-empty", "[version]")
{
    REQUIRE(std::strlen(viki::versionString()) > 0);
    REQUIRE(std::strlen(viki::versionSha()) > 0);
    REQUIRE(std::strlen(viki::occtVersionString()) > 0);
}

TEST_CASE("the version identity is derived from the CMake project", "[version]")
{
    const std::string declared = cmakeProjectVersion();
    INFO("CMakeLists read: " << VIKICAD_CMAKE_LISTS);
    REQUIRE_FALSE(declared.empty()); // the parser still finds project(... VERSION x.y.z)
    CHECK(std::string(viki::versionString()) == declared);

    // A short commit SHA, or "unknown" outside a git checkout — never a version
    // number, never a hand-typed placeholder.
    const std::string sha(viki::versionSha());
    CHECK((sha == "unknown" || std::regex_match(sha, std::regex("[0-9a-f]{7,40}"))));
    CHECK(sha != declared);
}

#ifdef VIKICAD_CLI_BIN
TEST_CASE("vikicad-cli --version reports the version of the source it was built from",
          "[version][cli]")
{
    const std::string declared = cmakeProjectVersion();
    REQUIRE_FALSE(declared.empty());

    QProcess proc;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    // The CLI is a QGuiApplication: give it the plugin it expects, whatever the
    // suite itself was launched under.
    env.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
    proc.setProcessEnvironment(env);
    proc.start(QStringLiteral(VIKICAD_CLI_BIN), {QStringLiteral("--version")});

    INFO("vikicad-cli: " << VIKICAD_CLI_BIN);
    REQUIRE(proc.waitForStarted(30000));
    REQUIRE(proc.waitForFinished(60000));
    REQUIRE(proc.exitStatus() == QProcess::NormalExit);
    REQUIRE(proc.exitCode() == 0);

    const QJsonDocument doc = QJsonDocument::fromJson(proc.readAllStandardOutput());
    REQUIRE(doc.isObject());
    const QJsonObject root = doc.object();
    REQUIRE(root.value(QStringLiteral("ok")).toBool());
    const QJsonObject result = root.value(QStringLiteral("result")).toObject();

    // The JSON shape of --version is unchanged; version and sha are now earned.
    CHECK(result.value(QStringLiteral("app")).toString().toStdString() == "vikicad-cli");
    CHECK(result.value(QStringLiteral("version")).toString().toStdString() == viki::versionString());
    CHECK(result.value(QStringLiteral("version")).toString().toStdString() == declared);
    CHECK(result.value(QStringLiteral("sha")).toString().toStdString() == viki::versionSha());
    CHECK_FALSE(result.value(QStringLiteral("occt")).toString().isEmpty());
}
#endif
