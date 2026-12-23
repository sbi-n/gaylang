# gay-lang

게이들이 쓰는 언어

[내려받기](https://github.com/sbi-n/gaylang/releases/latest) · [문서](https://sbi-n.github.io/gaylang/)

```
유형 손님 = { 이름: 게이문자열, 나이?: 게이숫자 }

게이함수 소개(누구: 손님) {
    만약 (누구.나이 == 보추) {
        반환 `${누구.이름}: 나이 비밀`
    }
    반환 `${누구.이름}: ${누구.나이}살`
}

print(소개({ 이름: "철수", 나이: 20 }))   // 철수: 20살
```

문법은 TypeScript를 닮았고, 동작은 Luau를 닮았습니다. 쓰는 법은 [문서](https://sbi-n.github.io/gaylang/)에 있습니다. 왜 이렇게 만들었는지는 [DESIGN.md](DESIGN.md)에 적었습니다.

## 자료형

```
보추        null
게이숫자    number
게이부울    boolean
게이문자열  string
게이버퍼    buffer
게이블      table
게이함수    function
게익체      object
```

## 내장 함수

```
print       값을 출력합니다
input       한 줄을 입력받습니다
error       에러를 냅니다
len         길이를 셉니다
type        자료형의 이름을 알려 줍니다
tonumber    숫자로 바꿉니다
tostring    문자열로 바꿉니다
time        유닉스 시간을 알려 줍니다
sleep       몇 초 쉽니다

수학        내림, 최대, 사인, 난수 …
삼십이비트  논리곱, 왼쪽시프트, 꺼내기 …
버퍼        만들기, u8읽기, f64쓰기 …
게이블      정렬, 거르기, 묶기, 짝들 …
게이문자열  나누기, 바꾸기, 앞채우기 …
```

## 사용법

```sh
gay_lang 파일.gay               # 실행합니다
gay_lang run --native 파일.gay  # 모두 기계어로 바꿔 실행합니다
gay_lang check 파일.gay         # 타입만 검사합니다
gay_lang dump 파일.gay          # 바이트코드를 보여 줍니다
gay_lang dump --ir 파일.gay     # 최적화가 끝난 IR을 보여 줍니다
gay_lang                        # 한 줄씩 실행합니다
```

## 임베딩

다른 프로그램에 넣어 쓸 수 있습니다. C 헤더 하나로 씁니다. 프로그램의 함수를 스크립트에 주고, 스크립트의 함수를 프로그램에서 호출합니다.

```c
gay_VM* vm = gay_open();
gay_define(vm, "게임.이동", "(x: 게이숫자, y: 게이숫자) => 보추", move, &player);
if (!gay_run(vm, "main.gay")) puts(gay_error(vm));
gay_close(vm);
```

쓰는 법은 [문서](https://sbi-n.github.io/gaylang/embedding/)에 있습니다.

## 예제

`examples/cube.gay`는 터미널에서 돌아가는 정육면체입니다. 창 높이가 23줄은 되어야 합니다. 끝낼 때는 Ctrl+C를 누릅니다.

`examples/chess`는 체스입니다. 컴퓨터와 둘 수 있습니다. 캐슬링도 앙파상도 승진도 됩니다.

```sh
gay_lang examples/cube.gay
gay_lang examples/chess/main.gay   # 컴퓨터와 둡니다
gay_lang examples/chess/opera.gay  # 1858년 모피의 경기를 따라 둡니다
```

`examples/embedding`은 gay-lang을 넣은 작은 C 프로그램입니다.

```sh
cmake -S examples/embedding -B build/game
cmake --build build/game
build/game/game examples/embedding/rules.gay
```

## 빌드

CMake 3.25 이상과 C++23 컴파일러가 필요합니다. Clang 21, GCC 13, Visual Studio 2026에서 확인했습니다.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

## 구조

소스는 다음 순서를 거쳐 바이트코드가 됩니다. 이 과정은 `compiler/compiler.cpp`의 `compileSource`에 있습니다.

```
소스 → 토큰 → AST → 이름 찾기 → 타입 검사 → IR → 인라인, 최적화 → 레지스터 배정 → 바이트코드
```

```
support/      글자와 숫자
source/       소스 파일과 에러 메시지
compiler/
  syntax/     토큰과 AST
  semantic/   이름 찾기
  types/      타입 검사와 추론
  ir/         IR, 인라이너, 최적화
  codegen/    레지스터 배정과 바이트코드 생성
library/      내장 함수
bytecode/     바이트코드 형식과 역어셈블러
vm/           가상 머신, 테이블, 가비지 컬렉터
native/       기계어 생성
cli/          명령줄과 REPL
include/      다른 프로그램에서 쓰는 헤더
embedding/    그 헤더의 구현
examples/     예제
tests/        테스트
docs/         문서
```

내장 함수는 모두 C++로 짰습니다. `library/`의 표에 한 줄씩 적혀 있습니다. 이름, 타입, 구현이 한 줄에 다 있습니다. 타입은 gay-lang 문법 그대로입니다.

```cpp
{"뒤집기", "<T>(목록: 리드온리 T[]) => T[]", reverse},
```

## 인라인

작은 함수는 호출하는 자리에 본문을 옮겨 넣습니다. 호출하는 비용이 사라지고, 옮긴 자리에서 계산을 더 줄일 수 있습니다. 람다를 받는 함수는 그 람다까지 함께 옮깁니다. 재귀 함수는 한 번만 옮깁니다.

어느 함수인지 미리 알 수 없으면 옮기지 않습니다. 테이블의 메서드, 값이 바뀌는 변수에 담긴 함수, `아무거나`로 받은 함수가 그렇습니다. 객체의 메서드는 아무도 다시 쓰지 않은 것만 옮깁니다. 내장 함수는 C++이라서 옮길 본문이 없습니다.

함수 안에서만 쓰는 작은 테이블과 객체는 만들지 않습니다. 필드를 레지스터에 바로 둡니다. 좌표를 더하는 함수처럼 작은 테이블을 반환하는 함수도, 본문을 옮기고 나면 이렇게 줄어듭니다.

옮겨도 결과는 같습니다. 에러가 났을 때 나오는 호출 경로도 같습니다. `gay_lang dump`로 보면 옮긴 명령 뒤에 원래 함수의 이름이 붙어 있습니다.

## 게이티브

`@게이티브`를 붙인 함수와 `#게이티브`로 시작하는 파일은 기계어로 실행합니다. macOS와 리눅스에서 됩니다. arm64와 x86-64를 모두 지원합니다. 그 밖의 환경에서는 가상 머신이 실행합니다. 얼마나 빨라지는지는 [문서](https://sbi-n.github.io/gaylang/native/#속도)에 있습니다.

바이트코드의 명령을 하나씩 기계어로 옮깁니다. 흔한 경우는 기계어가 직접 처리하고, 드문 경우는 C++ 함수를 호출합니다. 자주 쓰는 숫자는 레지스터에 둡니다.

값과 호출 기록은 가상 머신이 쓰던 자리에 그대로 둡니다. 그래서 기계어로 바꾼 함수와 바꾸지 않은 함수가 서로를 호출할 수 있습니다. 에러 처리와 가비지 컬렉션도 달라지지 않습니다.

프로세서마다 다른 코드는 `native/arm64_assembler.cpp`와 `native/x64_assembler.cpp`에만 있습니다.

## 테스트

```sh
python3 tests/run.py build/gay_lang            # 전부 돌립니다
python3 tests/run.py build/gay_lang narrowing  # 이름으로 골라 돌립니다
python3 tests/run.py build/gay_lang --native   # 전부 기계어로 돌립니다
```

테스트는 `tests/cases`에 있습니다. 나와야 할 결과는 소스에 주석으로 적습니다. `ctest --test-dir build`는 임베딩 테스트까지 함께 돌립니다.

`-DGAY_GC_STRESS=ON`으로 빌드하면 틈이 날 때마다 가비지를 치웁니다. 가비지 컬렉터의 버그를 찾을 때 씁니다.

## 배포

`v`로 시작하는 태그를 푸시하면 릴리즈가 만들어집니다. macOS, 리눅스, 윈도우의 실행 파일이 함께 올라갑니다.

문서는 `docs/`에 있습니다. 고쳐서 `main`에 푸시하면 사이트도 바뀝니다. 푸시하기 전에 미리 볼 수 있습니다.

```sh
cd docs
npm install
npm run docs:dev
```
