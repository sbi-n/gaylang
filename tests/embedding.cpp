// Tests the interface for other programs, see include/gaylang.h. Prints every difference.

#include <gaylang.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

std::atomic<int> failures = 0;

void expect(const std::string& what, const std::string& actual, const std::string& expected) {
    if (actual == expected) return;
    failures++;
    std::cout << "FAILED " << what << "\n--- expected\n" << expected << "\n--- actual\n" << actual << "\n";
}

void expect(const std::string& what, bool isTrue) {
    expect(what, isTrue ? "true" : "false", "true");
}

// A VM that remembers what its scripts print
struct Host {
    gay_VM* vm = gay_open();
    std::string output;

    Host() {
        const gay_Print print = [](void* host, const char* line, size_t length) {
            static_cast<Host*>(host)->output += std::string(line, length) + "\n";
        };
        gay_onPrint(vm, print, this);
    }
    ~Host() { gay_close(vm); }
    Host(const Host&) = delete;
    Host& operator=(const Host&) = delete;

    // What the script prints, or the error
    std::string run(const char* script) {
        output.clear();
        gay_addFile(vm, "main.gay", script);
        return gay_run(vm, "main") ? output : gay_error(vm);
    }
    void define(const char* name, const char* type, gay_Function function) {
        expect(std::string("define ") + name, gay_define(vm, name, type, function, this));
    }
    gay_Value getExport(const char* name) {
        gay_Value value;
        expect(std::string("export ") + name, gay_getExport(vm, "main.gay", name, nullptr, &value));
        return value;
    }
    std::string show(gay_Value value) { return gay_toString(vm, value, nullptr); }
};

gay_Value add(gay_VM*, const gay_Value* arguments, size_t count, void*) {
    double sum = 0;
    for (size_t i = 0; i < count; i++) sum += gay_toNumber(arguments[i]);
    return gay_number(sum);
}

// Calls the first argument with the second one
gay_Value callWith(gay_VM* vm, const gay_Value* arguments, size_t, void*) {
    gay_Value result;
    return gay_call(vm, arguments[0], arguments + 1, 1, &result) ? result : gay_fail(vm, nullptr);
}

void testFunctions() {
    Host host;
    host.define("더하기", "(...수들: 게이숫자[]) => 게이숫자", add);
    host.define("셈.더하기", "(가: 게이숫자, 나?: 게이숫자) => 게이숫자", add);
    host.define("셈.부르기", "<T, U>(함수: (값: T) => U, 값: T) => U", callWith);
    expect("calls", host.run(R"(
        print(더하기(1, 2, 3), 더하기(), 셈.더하기(4), 셈.더하기(4, 5))
        print(셈.부르기((수) => 수 * 2, 21), 셈.부르기((수) => 셈.더하기(수), 7))
        쪼이고 모음 = 셈
        print(모음.더하기(1, 1), len(셈))
    )"), "6 0 4 9\n42 7\n2 2\n");
    expect("wrong type", host.run("더하기(\"일\")"),
           "error: Type mismatch: expected `게이숫자`, got `\"일\"`\n --> main.gay:1:5\n  |\n1 | 더하기(\"일\")\n  |        ^^^^");
    expect("wrong member", host.run("셈.빼기(1)").starts_with("error: `셈` has no `빼기`\n"));
    expect("assignment", host.run("더하기 = 더하기").starts_with("error: Cannot assign to the builtin `더하기`\n"));
    expect("dynamic call", host.run("쪼이고 함수: 아무거나 = 더하기\n함수(1, \"이\")"),
           "error: Wrong argument 2 for `더하기`: expected `게이숫자`, got \"이\" (`게이문자열`)\n"
           " --> main.gay:2:1\n  |\n2 | 함수(1, \"이\")\n  | ^^^^^^^^^^^^^");

    host.define("print", "(값: 모름) => 보추", [](gay_VM* vm, const gay_Value* arguments, size_t, void* host) {
        static_cast<Host*>(host)->output += std::string("<") + gay_toString(vm, arguments[0], nullptr) + ">";
        return gay_null();
    });
    expect("replaced builtin", host.run("print([1, \"이\"])"), "<[1, \"이\"]>");

    expect("not a name", !gay_define(host.vm, "만약", "() => 보추", add, nullptr));
    expect("not a name", gay_error(host.vm), "error: `만약` cannot be a name");
    expect("not a function", !gay_define(host.vm, "값", "게이숫자", add, nullptr));
    expect("not a function", gay_error(host.vm), "error: `값` is a function, but its type is not: `게이숫자`");
    expect("wrong signature", !gay_define(host.vm, "가.나", "(x: 없음) => 보추", add, nullptr));
    expect("wrong signature", std::string(gay_error(host.vm)).starts_with("error: Cannot find type `없음`\n --> <가.나>:1:5\n"));
}

void testValues() {
    Host host;
    expect("value", gay_defineValue(host.vm, "버전", "게이숫자", gay_number(3)));
    expect("value in a library", gay_defineValue(host.vm, "수학.황금비", "게이숫자", gay_number(1.618)));
    const gay_Value list = gay_table(host.vm);
    for (int i = 0; i < 3; i++) gay_set(host.vm, list, gay_number(i), gay_string(host.vm, std::string(i + 1, '*').c_str()));
    expect("table", gay_defineValue(host.vm, "별들", "게이문자열[]", list));
    expect("values", host.run("print(버전, 수학.황금비, 수학.내림(1.5), 별들, len(별들))"), "3 1.618 1 [\"*\", \"**\", \"***\"] 3\n");
    expect("wrong value", !gay_defineValue(host.vm, "버전", "게이숫자", list));
    expect("wrong value", gay_error(host.vm),
           "error: Wrong value for `버전`: expected `게이숫자`, got [\"*\", \"**\", \"***\"] (`게이블`)");

    host.run(R"(
        내보내기 쪼이고 여덟글자 = "12345678"
        내보내기 쪼이고 빈글자 = ""
        내보내기 쪼이고 긴글 = 게이문자열.반복("가", 5000) + "끝"
        내보내기 쪼이고 표 = { 이름: "철수", 나이: 20, [1]: 찐 }
    )");
    size_t length = 0;
    for (const auto& [name, size] : {std::pair("여덟글자", 8), {"빈글자", 0}, {"긴글", 15003}}) {
        const char* text = gay_toString(host.vm, host.getExport(name), &length);
        expect(name, length == static_cast<size_t>(size) && std::string(text).size() == length);
    }
    const gay_Value table = host.getExport("표");
    expect("field", host.show(gay_getField(host.vm, table, "이름")), "철수");
    expect("missing field", gay_typeOf(gay_getField(host.vm, table, "성")) == GAY_NULL);
    expect("types", gay_typeOf(table) == GAY_TABLE && gay_typeOf(gay_number(0)) == GAY_NUMBER &&
                        gay_typeOf(gay_boolean(true)) == GAY_BOOLEAN && gay_typeOf(host.getExport("긴글")) == GAY_STRING);
    expect("conversions", !gay_toBoolean(gay_null()) && !gay_toBoolean(gay_boolean(false)) && gay_toBoolean(gay_number(0)) &&
                              gay_toNumber(table) == 0);
    std::string entries;
    gay_Value position = gay_null(), key, value;
    while (gay_next(host.vm, table, &position, &key, &value)) entries += host.show(key) + "=" + host.show(value) + " ";
    expect("entries", entries, "이름=철수 나이=20 1=찐 ");
    gay_setField(host.vm, table, "이름", gay_null());
    expect("changed table", host.show(table) + std::to_string(gay_length(table)), "{ 나이: 20, [1]: 찐 }2");
    expect("no table", gay_typeOf(gay_getField(host.vm, gay_number(1), "x")) == GAY_NULL);
    expect("no table", gay_error(host.vm), "error: Cannot read `x` of 1, which is not a table");
    expect("no key", !gay_set(host.vm, table, gay_number(std::numeric_limits<double>::quiet_NaN()), gay_null()));
}

void testBuffers() {
    Host host;
    const uint32_t numbers[] = {7, 40, 0x01020304};
    const gay_Value buffer = gay_buffer(host.vm, numbers, sizeof numbers);
    expect("buffer", gay_defineValue(host.vm, "자료", "게이버퍼", buffer));
    expect("contents", host.run("print(자료, 버퍼.u32읽기(자료, 4))\n버퍼.f32쓰기(자료, 0, 0.5)"),
           "<게이버퍼 07 00 00 00 28 00 00 00 04 03 02 01> 40\n");
    size_t length = 0;
    auto* const bytes = static_cast<unsigned char*>(gay_toBytes(buffer, &length));
    expect("bytes", length == sizeof numbers && gay_length(buffer) == length && bytes[3] == 0x3F && bytes[4] == 40);
    bytes[4] = 41;
    expect("written bytes", host.run("print(버퍼.u8읽기(자료, 4), 버퍼.f32읽기(자료, 0))"), "41 0.5\n");

    const gay_Value zeros = gay_buffer(host.vm, nullptr, 3);
    expect("zeros", host.show(zeros), "<게이버퍼 00 00 00>");
    expect("empty", host.show(gay_buffer(host.vm, nullptr, 0)), "<게이버퍼>");
    expect("types", gay_typeOf(zeros) == GAY_BUFFER && !gay_toBytes(gay_number(1), &length) && length == 0);
    expect("too large", gay_typeOf(gay_buffer(host.vm, nullptr, SIZE_MAX)) == GAY_NULL);
    expect("too large", gay_error(host.vm), "error: The buffer is too large");
}

void testScripts() {
    Host host;
    gay_addFile(host.vm, "공용/동물.gay", R"(
        print("동물")
        내보내기 유형 위치 = { x: 게이숫자, y: 게이숫자 }
        내보내기 게익체 동물 {
            이름: 게이문자열
            내부 나이 = 3
            동물(나, 이름: 게이문자열) { 나.이름 = 이름 }
            인사(나, 말: 게이문자열) { 반환 `${나.이름}: ${말}` }
        }
    )");
    const char* script = R"(
        가져오기 { 동물 } "공용/동물"
        print("main")
        조이고 점수 = 0
        내보내기 게이함수 얻기(만큼: 게이숫자) {
            점수 += 만큼
            반환 점수
        }
        내보내기 쪼이고 고양이 = 동물("나비")
        내보내기 게이함수 실패(이유: 모름) { error({ 이유 }) }
    )";
    expect("import", host.run(script), "동물\nmain\n");
    const gay_Value gain = host.getExport("얻기");
    const gay_Value five = gay_number(5);
    gay_Value result;
    expect("call", gay_call(host.vm, gain, &five, 1, nullptr) && gay_call(host.vm, gain, &five, 1, &result));
    expect("result", host.show(result), "10");
    expect("missing argument", !gay_call(host.vm, gain, nullptr, 0, nullptr));
    expect("missing argument", gay_error(host.vm), "error: Wrong argument 1 for `얻기`: expected `게이숫자`, got 보추 (`보추`)");
    expect("thrown table", !gay_call(host.vm, host.getExport("실패"), &five, 1, &result));
    expect("thrown table", host.show(result), "{ 이유: 5 }");
    expect("trace", std::string(gay_error(host.vm)).starts_with("error: { 이유: 5 }\n  --> main.gay:10:"));

    const gay_Value cat = host.getExport("고양이");
    const gay_Value arguments[] = {cat, gay_string(host.vm, "야옹")};
    expect("method", gay_call(host.vm, gay_getField(host.vm, cat, "인사"), arguments, 2, &result));
    expect("method", host.show(result), "나비: 야옹");
    expect("private field", gay_typeOf(gay_getField(host.vm, cat, "나이")) == GAY_NULL);
    expect("private field", std::string(gay_error(host.vm)).starts_with("error: `나이` is `내부`"));

    gay_Value value;
    expect("typed export", gay_getExport(host.vm, "main.gay", "얻기", "(만큼: 게이숫자) => 게이숫자", &value));
    expect("wrong type", !gay_getExport(host.vm, "main.gay", "얻기", "(만큼: 게이문자열) => 게이숫자", &value));
    expect("wrong type", std::string(gay_error(host.vm)).find("--> main.gay:5:") != std::string::npos);
    expect("no export", !gay_getExport(host.vm, "main.gay", "없음", nullptr, &value));
    expect("no export", gay_error(host.vm), "error: `main.gay` does not export `없음`");
    expect("not run", !gay_getExport(host.vm, "다른.gay", "없음", nullptr, &value));

    expect("run again", host.run(script), "main\n");
    expect("new function", gay_call(host.vm, host.getExport("얻기"), &five, 1, &result) && gay_toNumber(result) == 5);
    expect("old function", gay_call(host.vm, gain, &five, 1, &result) && gay_toNumber(result) == 15);

    host.output.clear();
    expect("share", gay_share(host.vm, "공용/동물"));
    expect("share runs once", host.output, "");
    host.define("거리", "(가: 위치, 나: 위치) => 게이숫자", [](gay_VM* vm, const gay_Value* at, size_t, void*) {
        return gay_number(gay_toNumber(gay_getField(vm, at[1], "x")) - gay_toNumber(gay_getField(vm, at[0], "x")));
    });
    expect("shared names", host.run(R"(
        쪼이고 집: 위치 = { x: 1, y: 2 }
        print(거리(집, { x: 5, y: 2 }), 동물("야옹이"):인사("안녕"))
    )"), "4 야옹이: 안녕\n");

    expect("disk", host.run("가져오기 { 비밀 } \"../CMakeLists.txt\"").starts_with("error: Cannot find file: ../CMakeLists.txt.gay\n"));
    expect("missing file", !gay_run(host.vm, "없는 파일.gay"));
    expect("missing file", gay_error(host.vm), "error: Cannot open `없는 파일.gay`");
    expect("run with a warning", host.run("만약 (len([])) { print(1) }"), "1\n");
    expect("warning", std::string(gay_error(host.vm)).starts_with("warning: This condition is always true"));
    expect("run without one", host.run("print(2)"), "2\n");
    expect("no warning", gay_error(host.vm), "");
}

void testErrors() {
    Host host;
    host.define("부르기", "(함수: (값: 게이숫자) => 모름, 값: 게이숫자) => 모름", callWith);
    host.define("실패", "() => 보추", [](gay_VM* vm, const gay_Value*, size_t, void*) { return gay_fail(vm, "안 됨"); });
    host.define("예외", "() => 보추", [](gay_VM*, const gay_Value*, size_t, void*) -> gay_Value {
        throw std::runtime_error("from C++");
    });
    host.define("틀린결과", "() => 게이문자열", [](gay_VM*, const gay_Value*, size_t, void*) { return gay_number(1); });
    host.define("다시실행", "() => 보추", [](gay_VM* vm, const gay_Value*, size_t, void*) {
        return gay_run(vm, "main.gay") ? gay_null() : gay_fail(vm, nullptr);
    });
    expect("caught", host.run(R"(
        쪼이고 함수들 = [실패, 예외, () => 부르기((수) => { error(`값 ${수}`) }, 7), () => { print(틀린결과()) }, 다시실행]
        팡팡 (_, 함수 인 함수들) {
            시도 { 함수() } 처리 (오류) { print(오류) } 결국 { print("끝") }
        }
    )"), "안 됨\n끝\nfrom C++\n끝\n값 7\n끝\n"
         "Wrong result of `틀린결과`: expected `게이문자열`, got 1 (`게이숫자`)\n끝\n"
         "`gay_run` cannot be used while a script is running\n끝\n");
    expect("trace through both", host.run("게이함수 안(수: 게이숫자) {\nerror(\"깊은 곳\")\n}\n부르기(안, 1)"),
           "error: 깊은 곳\n --> main.gay:2:1\n  |\n2 | error(\"깊은 곳\")\n  | ^^^^^^^^^^^^^^^^\n"
           "  called from main.gay:4 (<top level>)");

    // A callback that fails, although the script around it handles errors
    host.define("알리기", "(함수: () => 모름) => 게이문자열", [](gay_VM* vm, const gay_Value* arguments, size_t, void*) {
        return gay_call(vm, arguments[0], nullptr, 0, nullptr) ? gay_string(vm, "") : gay_string(vm, gay_error(vm));
    });
    expect("place of a handled error", host.run("시도 {\nprint(알리기(() => error(\"이런\")))\n} 처리 (_) {}"),
           "error: 이런\n --> main.gay:2:17\n  |\n2 | print(알리기(() => error(\"이런\")))\n  |                    ^^^^^^^^^^^^^\n"
           "  called from main.gay:2 (<top level>)\n");

    // After an error at the top level, the file starts over the next time.
    gay_addFile(host.vm, "수.gay", "내보내기 쪼이고 수 = 1\nerror(\"아직\")");
    expect("failed import", host.run("가져오기 { 수 } \"수\"\nprint(수)").starts_with("error: 아직\n"));
    gay_addFile(host.vm, "수.gay", "내보내기 쪼이고 수 = 2");
    expect("next try", host.run("가져오기 { 수 } \"수\"\nprint(수)"), "2\n");

    // A function of the VM that calls back, from the outside
    host.run("내보내기 쪼이고 정렬 = 게이블.정렬\n내보내기 게이함수 견주기(가: 아무거나, 나: 아무거나) { 반환 가 - 나 }");
    const gay_Value list = gay_table(host.vm);
    for (int i = 0; i < 100; i++) gay_set(host.vm, list, gay_number(i), gay_number((i * 37) % 100));
    const gay_Value arguments[] = {list, host.getExport("견주기")};
    gay_Value sorted;
    expect("sort", gay_call(host.vm, host.getExport("정렬"), arguments, 2, &sorted));
    bool isSorted = gay_length(sorted) == 100;
    for (int i = 0; i < 100; i++) isSorted &= gay_toNumber(gay_get(host.vm, sorted, gay_number(i))) == i;
    expect("sorted", isSorted);
}

void testLifetime() {
    Host host;
    host.run(R"(
        내보내기 게이함수 쓰레기(개수: 게이숫자) {
            조이고 모음: 게이문자열[] = []
            팡팡 (조이고 i = 0; i < 개수; i += 1) { 모음 = [모음[0] ?? "", `쓰레기 ${i}`] }
        }
        내보내기 게이함수 만들기(수: 게이숫자) { 반환 { 수, 글: `값 ${수}` } }
    )");
    const gay_Value waste = host.getExport("쓰레기");
    const gay_Value create = host.getExport("만들기");
    const gay_Value many = gay_number(100'000);
    const gay_Value one = gay_number(1);
    gay_Value held, kept;
    expect("held", gay_call(host.vm, create, &one, 1, &held));
    const size_t scope = gay_openScope(host.vm);
    expect("kept", gay_call(host.vm, create, &many, 1, &kept));
    gay_keep(host.vm, kept);
    for (int i = 0; i < 100'000; i++) gay_string(host.vm, "only for a moment");
    gay_closeScope(host.vm, scope);
    expect("garbage", gay_call(host.vm, waste, &many, 1, nullptr));
    expect("values live", host.show(held) + host.show(kept), "{ 수: 1, 글: \"값 1\" }{ 수: 100000, 글: \"값 100000\" }");
    gay_release(host.vm, kept);
}

void testStop() {
    Host host;
    host.define("멈춰", "() => 보추", [](gay_VM* vm, const gay_Value*, size_t, void*) {
        gay_stop(vm);
        return gay_null();
    });
    for (const char* script : {
             "시도 { 멈춰(); 앙앙 (찐) {} } 처리 (_) { print(1) } 결국 { print(2) }",
             "게이함수 피보(n: 게이숫자): 게이숫자 { 반환 n < 2 && n || 피보(n - 1) + 피보(n - 2) }\n멈춰()\nprint(피보(90))",
             "멈춰()\n팡팡 (조이고 i = 0; ; i += 1) { 시도 { print(len(`${i}`)) } 처리 (_) {} }",
             "멈춰()\n앙앙 (찐) { sleep(1000) }",
             "게이블.정렬([2, 1], (가, 나) => { 멈춰()\n앙앙 (찐) {}\n반환 가 - 나 })",
         }) {
        for (const std::string attribute : {"", "#게이티브\n"}) {
            const std::string result = host.run((attribute + script).c_str());
            expect(script, result.starts_with("error: The script was stopped\n") && host.output.empty());
        }
    }
    gay_stop(host.vm); // comes too late
    expect("next run", host.run("팡팡 (조이고 i = 0; i < 3; i += 1) { print(i) }"), "0\n1\n2\n");

    std::thread watch([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        gay_stop(host.vm);
    });
    expect("from another thread", host.run("앙앙 (찐) {}").starts_with("error: The script was stopped\n"));
    watch.join();
}

// Many VMs at the same time
void testThreads() {
    std::vector<std::thread> threads;
    for (int number = 0; number < 8; number++) {
        threads.emplace_back([number] {
            Host host;
            if (number % 2 == 0) gay_useNative(host.vm);
            gay_defineValue(host.vm, "번호", "게이숫자", gay_number(number));
            host.define("더하기", "(가: 게이숫자, 나: 게이숫자) => 게이숫자", add);
            expect("thread", host.run(R"(
                조이고 합 = 0
                팡팡 (조이고 i = 0; i < 20000; i += 1) { 합 = 더하기(합, len(`${i}`) + 번호) }
                print(합)
            )"), std::to_string(88890 + number * 20000) + "\n");
        });
    }
    for (std::thread& thread : threads) thread.join();
}

}

int main() {
    testFunctions();
    testValues();
    testBuffers();
    testScripts();
    testErrors();
    testLifetime();
    testStop();
    testThreads();
    std::cout << (failures == 0 ? "All passed\n" : std::to_string(failures) + " failed\n");
    return failures == 0 ? 0 : 1;
}
