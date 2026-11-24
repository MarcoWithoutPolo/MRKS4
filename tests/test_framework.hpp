#pragma once
// Minimal dependency-free test framework. Each test file is its own executable:
//
//   TEST_CASE(parses_header) { CHECK_EQ(1 + 1, 2); }
//   int main() { return tf::run_all(); }

#include <cstdio>
#include <exception>
#include <sstream>
#include <string>
#include <vector>

namespace tf {

struct Failure : std::exception {
    std::string message;
    explicit Failure(std::string m) : message(std::move(m)) {}
    const char* what() const noexcept override { return message.c_str(); }
};

struct Case {
    const char* name;
    void (*fn)();
};

inline std::vector<Case>& cases() {
    static std::vector<Case> c;
    return c;
}

struct Registrar {
    Registrar(const char* name, void (*fn)()) { cases().push_back({name, fn}); }
};

inline std::string where(const char* file, int line) {
    return std::string(file) + ":" + std::to_string(line) + ": ";
}

inline int run_all() {
    int failed = 0;
    for (const auto& c : cases()) {
        try {
            c.fn();
            std::printf("[ PASS ] %s\n", c.name);
        } catch (const Failure& f) {
            ++failed;
            std::printf("[ FAIL ] %s\n         %s\n", c.name, f.what());
        } catch (const std::exception& e) {
            ++failed;
            std::printf("[ FAIL ] %s\n         unexpected exception: %s\n", c.name, e.what());
        } catch (...) {
            ++failed;
            std::printf("[ FAIL ] %s\n         unknown exception\n", c.name);
        }
    }
    std::printf("%zu test(s), %d failure(s)\n", cases().size(), failed);
    return failed == 0 ? 0 : 1;
}

}  // namespace tf

#define TEST_CASE(name)                                        \
    static void name();                                        \
    static const ::tf::Registrar name##_registrar(#name, &name); \
    static void name()

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) throw ::tf::Failure(::tf::where(__FILE__, __LINE__) + "CHECK(" #cond ")"); \
    } while (0)

#define CHECK_EQ(actual, expected)                                                      \
    do {                                                                                \
        /* copies, not references: `actual` may be e.g. optional<T>{}.value() */      \
        const auto tf_a_ = (actual);                                                    \
        const auto tf_e_ = (expected);                                                  \
        if (!(tf_a_ == tf_e_)) {                                                        \
            std::ostringstream tf_os_;                                                  \
            tf_os_ << ::tf::where(__FILE__, __LINE__) << "CHECK_EQ(" #actual ", " #expected \
                   << ")\n           actual:   " << tf_a_ << "\n           expected: " << tf_e_; \
            throw ::tf::Failure(tf_os_.str());                                          \
        }                                                                               \
    } while (0)

/// Expects `expr` to throw a std::exception whose what() contains `substring`.
#define CHECK_THROWS_WITH(expr, substring)                                                  \
    do {                                                                                    \
        bool tf_threw_ = false;                                                             \
        try {                                                                               \
            (void)(expr);                                                                   \
        } catch (const ::tf::Failure&) {                                                    \
            throw;                                                                          \
        } catch (const std::exception& tf_e_) {                                             \
            tf_threw_ = true;                                                               \
            if (std::string(tf_e_.what()).find(substring) == std::string::npos) {           \
                throw ::tf::Failure(::tf::where(__FILE__, __LINE__) + "exception '" +       \
                                    tf_e_.what() + "' does not contain '" + (substring) + "'"); \
            }                                                                               \
        }                                                                                   \
        if (!tf_threw_)                                                                     \
            throw ::tf::Failure(::tf::where(__FILE__, __LINE__) + "expected exception from " #expr); \
    } while (0)
