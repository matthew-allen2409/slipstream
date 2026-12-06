#pragma once

/// @file
/// @brief Test helpers shared by the CSV reader and Q&T reader tests.

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <ostream>
#include <string>
#include <string_view>
#include <system_error>

#include "csv_error.hpp"

namespace slipstream::replay {
/// @brief Prints error kinds by name in gtest failure messages instead of as raw integers.
///
/// Found by gtest through argument-dependent lookup, so it must live in CsvErrorKind's namespace.
inline void PrintTo(CsvErrorKind kind, std::ostream* os) {
    *os << to_string(kind);
}
}  // namespace slipstream::replay

namespace slipstream::test {

/// @brief A temporary CSV file for one test.
///
/// Writes `contents` byte for byte to a file unique to the current test, and removes it on exit.
/// Not copyable or movable, so the file has exactly one owner.
class TempCsv {
public:
    /// @brief Creates the file under gtest's TempDir() and writes `contents` to it.
    ///
    /// The name is built from the current test's suite and name, plus a counter, so tests never
    /// share a file.
    explicit TempCsv(std::string_view contents) {
        const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
        // Parameterised test names contain '/' and quotes, so keep only filename-safe chars.
        std::string name = std::string{info->test_suite_name()} + "." + info->name();
        for (char& c : name) {
            const bool safe = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                              (c >= '0' && c <= '9') || c == '.' || c == '_';
            if (!safe) {
                c = '_';
            }
        }
        m_path = (std::filesystem::path{::testing::TempDir()} /
                  (name + "." + std::to_string(s_counter++) + ".csv"))
                     .string();
        std::ofstream out{m_path, std::ios::binary | std::ios::trunc};
        out << contents;
    }
    /// @brief Removes the file, ignoring any error.
    ~TempCsv() {
        std::error_code ec;
        std::filesystem::remove(m_path, ec);
    }
    TempCsv(const TempCsv&) = delete;
    TempCsv& operator=(const TempCsv&) = delete;
    TempCsv(TempCsv&&) = delete;
    TempCsv& operator=(TempCsv&&) = delete;

    /// @brief Full path of the file.
    [[nodiscard]] const std::string& path() const noexcept { return m_path; }

private:
    /// Makes each name unique when one test creates several files.
    static inline int s_counter = 0;
    /// Full path of the file.
    std::string m_path;
};

}  // namespace slipstream::test
