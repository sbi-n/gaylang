# gay-lang

TypeScript처럼 쓰고 Luau처럼 움직이는 언어다. 이름은 개판이다.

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

쓰는 법은 [문서](https://sbi-n.github.io/gaylang/)에, 그렇게 정한 이유는 [DESIGN.md](DESIGN.md)에 적었다.

## 자료형

```
보추        null
게이숫자    number
게이부울    boolean
게이문자열  string
게이블      table
게이함수    function
게익체      object
```

## 내장 함수

```
print       값을 출력한다
input       한 줄을 읽는다
error       에러를 낸다
len         길이를 센다
type        타입 이름을 알려 준다
tonumber    숫자로 바꾼다
tostring    문자열로 바꾼다
time        유닉스 시간을 알려 준다
sleep       몇 초 쉰다

수학        내림, 최대, 사인, 난수 …
게이블      정렬, 거르기, 묶기, 짝들 …
게이문자열  나누기, 바꾸기, 앞채우기 …
```

## 빌드

CMake 3.25와 C++23 컴파일러가 필요하다. macOS, 리눅스, 윈도우에서 Clang 21, GCC 13, Visual Studio 2026으로 확인했다.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

`v`로 시작하는 태그를 올리면 세 운영체제의 실행 파일이 릴리즈에 올라간다.

## 사용법

```sh
gay_lang 파일.gay              # 실행한다
gay_lang run --native 파일.gay # 모두 기계어로 바꿔 실행한다
gay_lang check 파일.gay        # 타입만 검사한다
gay_lang dump 파일.gay         # 바이트코드를 본다
gay_lang dump --ir 파일.gay    # 최적화한 IR을 본다
gay_lang                       # 한 줄씩 실행한다
```

## 예제

`examples/cube.gay`는 터미널에서 돌아가는 정육면체다. 창 높이는 23줄 이상이어야 한다. Ctrl+C로 끝낸다.

`examples/chess`는 체스다. 캐슬링, 앙파상, 승진까지 규칙대로 둔다. 컴퓨터는 세 수 앞을 본다.

```sh
gay_lang examples/cube.gay
gay_lang examples/chess/main.gay     # 컴퓨터와 둔다
gay_lang examples/chess/opera.gay    # 1858년 모피의 경기를 따라 둔다
```

## 구조

소스는 다음 순서로 바이트코드가 된다.

```
글자 → 토큰 → AST → 이름 찾기 → 타입 검사 → IR → 인라인과 최적화 → 레지스터 배정 → 바이트코드
```

이 흐름은 `compiler/compiler.cpp`의 `compileSource`에 그대로 드러난다.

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
bytecode/     바이트코드의 형식과 역어셈블러
vm/           가상 머신, 테이블, 가비지 컬렉터
native/       기계어 생성
cli/          명령줄과 REPL
examples/     예제
tests/        테스트
docs/         문서
```

내장 함수는 모두 C++로 짰다. 이름, 타입, 구현을 `library/`의 표 한 줄에 함께 적는다. 타입은 gay-lang 문법 그대로다.

```cpp
{"뒤집기", "<T>(목록: 리드온리 T[]) => T[]", reverse},
```

## 인라이너

작은 함수는 부르는 자리에 몸을 옮겨 심는다. 부르는 비용이 사라지고, 옮긴 자리에서 계산이 한 번 더 줄어든다. 람다를 받는 함수도 그 람다까지 함께 옮긴다. 재귀 함수는 자기 몸에 한 번만 옮긴다.

테이블의 메서드, 바뀌는 변수에 든 함수, `아무거나`로 받은 함수는 옮기지 않는다. 어느 함수인지 미리 알 수 없기 때문이다. 객체의 메서드는 아무도 다시 쓰지 않은 것만 옮긴다. 내장 함수도 옮기지 않는다. C++이라 옮길 몸이 없다.

옮겨도 겉으로는 달라지지 않는다. 에러가 나면 호출 경로도 원래대로 나온다. `dump`로 보면 옮겨 온 명령 뒤에 원래 함수의 이름이 붙는다.

## 게이티브

`@게이티브`를 붙인 함수와 `#게이티브`로 시작하는 파일은 기계어로 실행한다. arm64와 x86-64에서 된다. 윈도우와 다른 프로세서에서는 가상 머신이 그대로 실행한다.

바이트코드를 명령 하나씩 기계어로 옮긴다. 흔한 경우는 기계어가 직접 하고, 드문 경우는 C++ 함수를 부른다. 자주 쓰는 숫자는 프로세서의 레지스터에 둔다.

값과 호출 기록은 가상 머신이 쓰던 자리에 그대로 둔다. 그래서 기계어로 바꾼 함수와 바꾸지 않은 함수가 서로 부를 수 있다. 에러와 가비지 컬렉션도 똑같이 움직인다.

얼마나 빨라지는지는 하는 일에 달렸다. 계산과 호출이 많으면 세 배에서 여덟 배까지, 배열을 많이 만지면 두 배쯤 빨라진다. 문자열이나 객체를 만들고 내장 함수를 부르는 일이 대부분이면 거의 그대로다. 그 일은 원래 C++이 하기 때문이다.

프로세서마다 다른 부분은 `native/arm64_assembler.cpp`와 `native/x64_assembler.cpp`에만 있다. 나머지는 함께 쓴다.

## 테스트

```sh
python3 tests/run.py build/gay_lang            # 전부 돌린다
python3 tests/run.py build/gay_lang narrowing  # 이름으로 골라 돌린다
python3 tests/run.py build/gay_lang --native   # 전부 기계어로 돌린다
```

기대하는 결과는 `tests/cases`의 소스에 주석으로 적는다.

`-DGAY_GC_STRESS=ON`으로 빌드하면 틈이 날 때마다 가비지를 치운다. 컬렉터의 버그를 찾을 때 쓴다.

## 문서

`docs/`를 고쳐 `main`에 올리면 [문서](https://sbi-n.github.io/gaylang/)가 바뀐다. 올리기 전에는 이렇게 본다.

```sh
cd docs
npm install
npm run docs:dev
```
