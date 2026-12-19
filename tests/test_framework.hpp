#pragma once

#include <exception>
#include <iostream>
#include <sstream>
#include <string>

namespace test {

inline int g_checks = 0;
inline int g_failures = 0;

struct Failure : std::runtime_error {
    explicit Failure(const std::string& what) : std::runtime_error(what) {}
};

inline void reportFailure(const char* expr, const char* file, int line) {
    ++g_failures;
    std::cerr << "  FAIL: " << expr << " (" << file << ":" << line << ")\n";
}

inline void run(const char* name, void (*fn)()) {
    std::cout << "[ RUN  ] " << name << "\n";
    try {
        fn();
    } catch (const std::exception& e) {
        ++g_failures;
        std::cerr << "  EXCEPTION: " << e.what() << "\n";
    } catch (...) {
        ++g_failures;
        std::cerr << "  EXCEPTION: unknown\n";
    }
    std::cout << "[ DONE ] " << name << "\n";
}

} // namespace test

#define REQUIRE(cond)                                                          \
    do {                                                                       \
        ++test::g_checks;                                                      \
        if (!(cond)) {                                                         \
            std::ostringstream oss;                                            \
            oss << "REQUIRE failed: " #cond << " at " << __FILE__ << ":"       \
                << __LINE__;                                                   \
            throw test::Failure(oss.str());                                    \
        }                                                                      \
    } while (0)

#define CHECK(cond)                                                            \
    do {                                                                       \
        ++test::g_checks;                                                      \
        if (!(cond)) {                                                         \
            test::reportFailure(#cond, __FILE__, __LINE__);                    \
        }                                                                      \
    } while (0)
