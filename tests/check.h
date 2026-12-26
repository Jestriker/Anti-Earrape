#pragma once
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

struct TestCase { const char* name; std::function<void()> run; };
inline std::vector<TestCase>& tests() { static std::vector<TestCase> t; return t; }
inline int& failures() { static int f = 0; return f; }
struct Register { Register(const char* n, std::function<void()> f) { tests().push_back({n, std::move(f)}); } };

#define AE_CAT2(a, b) a##b
#define AE_CAT(a, b) AE_CAT2(a, b)
#define TEST(name) \
    static void AE_CAT(test_, __LINE__)(); \
    static Register AE_CAT(reg_, __LINE__)(name, AE_CAT(test_, __LINE__)); \
    static void AE_CAT(test_, __LINE__)()
#define CHECK(cond) \
    do { if (!(cond)) { ++failures(); std::printf("    %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_NEAR(a, b, tol) \
    do { const double x_ = (a), y_ = (b); if (!(std::fabs(x_ - y_) <= (tol))) { ++failures(); \
        std::printf("    %s:%d: %s = %.4f, expected %.4f +/- %.4f\n", __FILE__, __LINE__, #a, x_, y_, double(tol)); } } while (0)

inline int runTests(const char* filter) {
    int bad = 0, ran = 0;
    for (auto& t : tests()) {
        if (filter && !std::string(t.name).starts_with(filter)) continue;
        const int before = failures();
        t.run();
        ++ran;
        if (failures() != before) { ++bad; std::printf("FAIL  %s\n", t.name); }
    }
    std::printf("%d of %d tests passed\n", ran - bad, ran);
    return ran == 0 || bad ? 1 : 0;
}
