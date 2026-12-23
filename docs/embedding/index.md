---
order: 7
---

# 임베딩

gay-lang은 다른 프로그램에 넣어 쓸 수 있습니다. C 헤더 하나로 씁니다. C++에서도 그대로 됩니다.

```c
#include <gaylang.h>
#include <stdio.h>

int main(void) {
    gay_VM* vm = gay_open();
    if (!gay_run(vm, "main.gay")) puts(gay_error(vm));
    gay_close(vm);
}
```

`gay_run`은 파일을 컴파일해서 실행합니다. 실패하면 `false`를 반환합니다. 컴파일하다가 난 에러도, 실행하다가 난 에러도 `gay_error`로 읽습니다. 에러에는 파일 이름과 줄 번호가 들어 있습니다.

문자열은 모두 UTF-8입니다.

## 프로젝트에 넣기

CMake로 가져옵니다. C++23 컴파일러가 필요합니다.

```cmake
project(game C CXX)

include(FetchContent)
FetchContent_Declare(gaylang
    GIT_REPOSITORY https://github.com/sbi-n/gaylang
    GIT_TAG main)
FetchContent_MakeAvailable(gaylang)

add_executable(game main.c)
target_link_libraries(game PRIVATE gaylang::gaylang)
```

소스를 내려받아 두었으면 `add_subdirectory`를 써도 됩니다. 저장소의 `examples/embedding`에 작은 예제가 있습니다.

## 스크립트에 함수 주기

C 함수를 만들고 `gay_define`으로 이름과 타입을 붙입니다. 타입은 gay-lang 문법 그대로 적습니다.

```c
static gay_Value move(gay_VM* vm, const gay_Value* arguments, size_t count, void* context) {
    Player* player = context;
    player->x += gay_toNumber(arguments[0]);
    player->y += gay_toNumber(arguments[1]);
    return gay_null();
}

gay_define(vm, "게임.이동", "(x: 게이숫자, y: 게이숫자) => 보추", move, &player);
```

```gay
게임.이동(2, 0)
게임.이동("앞")  // 컴파일 에러
```

스크립트는 컴파일할 때 이 타입으로 검사합니다. 그래서 C 함수에서 인자를 다시 검사하지 않아도 됩니다. 생략한 인자는 `보추`로 들어옵니다. 테이블의 내용물만은 검사하지 않습니다.

이름에 점을 찍으면 `수학`이나 `게이블` 같은 라이브러리가 됩니다. 함수가 아닌 값은 `gay_defineValue`로 줍니다. 이미 있는 이름에 다시 붙이면 새것으로 바뀝니다. `print`나 `input`도 바꿀 수 있습니다.

에러를 낼 때는 `gay_fail`을 반환합니다. 스크립트에서는 `시도`로 처리할 수 있습니다.

```c
return gay_fail(vm, "그쪽은 벽입니다");
```

## 스크립트의 함수 호출하기

스크립트가 내보낸 것은 `gay_getExport`로 꺼내고, 함수는 `gay_call`로 호출합니다.

```gay
// main.gay
내보내기 게이함수 갱신(초: 게이숫자) {
    게임.이동(초 * 3, 0)
}
```

```c
gay_Value update;
if (!gay_getExport(vm, "main.gay", "갱신", "(초: 게이숫자) => 보추", &update)) puts(gay_error(vm));

gay_Value arguments[] = {gay_number(0.5)};
if (!gay_call(vm, update, arguments, 1, NULL)) puts(gay_error(vm));
```

내보낸 함수의 타입이 적은 것과 다르면 `gay_getExport`가 실패합니다. 반환값이 필요하면 마지막에 `NULL` 대신 변수의 주소를 넣습니다.

자주 실행할 것은 이렇게 함수로 만들어 호출합니다. `gay_run`은 실행할 때마다 새로 컴파일하고, 그 코드는 `gay_close`를 할 때까지 메모리에 남기 때문입니다.

## 값

| 타입 | 만들기 | 읽기 |
| --- | --- | --- |
| `보추` | `gay_null()` | `gay_typeOf(value) == GAY_NULL` |
| `게이숫자` | `gay_number(1.5)` | `gay_toNumber(value)` |
| `게이부울` | `gay_boolean(true)` | `gay_toBoolean(value)` |
| `게이문자열` | `gay_string(vm, "철수")` | `gay_toString(vm, value, NULL)` |
| `게이버퍼` | `gay_buffer(vm, bytes, length)` | `gay_toBytes(value, &length)` |
| `게이블` | `gay_table(vm)` | `gay_getField(vm, value, "이름")` |

`gay_toBytes`는 버퍼의 주소를 반환합니다. 그 메모리를 스크립트와 함께 쓰므로 데이터가 커도 복사하지 않고 주고받을 수 있습니다.

테이블에 넣을 때는 `gay_setField`를 씁니다. 키가 이름이 아니면 `gay_get`과 `gay_set`을 씁니다. 길이는 `gay_length`로 재고, 하나씩 볼 때는 `gay_next`를 씁니다.

```c
gay_Value position = gay_null(), key, value;
while (gay_next(vm, table, &position, &key, &value)) {
    printf("%s: %g\n", gay_toString(vm, key, NULL), gay_toNumber(value));
}
```

### 값의 수명

C 함수 안에서 얻은 값은 그 함수가 끝날 때까지 남아 있습니다. 밖에서 얻은 값은 `gay_close`를 할 때까지 남습니다. 오래 도는 프로그램에서는 메모리가 쌓이므로 범위를 정해 줍니다.

```c
size_t scope = gay_openScope(vm);
gay_call(vm, update, arguments, 1, &result);
gay_closeScope(vm, scope);  // 그사이에 얻은 값을 버립니다
```

더 오래 둘 값은 `gay_keep`으로 남기고, 다 쓰면 `gay_release`로 놓습니다.

## 메모리에 있는 스크립트

`gay_addFile`로 넣은 스크립트는 파일이 없어도 실행됩니다.

```c
gay_addFile(vm, "main.gay", "가져오기 { 이름 } \"설정\"\nprint(이름)");
gay_addFile(vm, "설정.gay", "내보내기 쪼이고 이름 = \"철수\"");
gay_run(vm, "main.gay");
```

이런 스크립트는 메모리에 있는 다른 스크립트만 가져옵니다. 디스크에 있는 파일은 읽지 못합니다.

## 모든 스크립트에 이름 주기

`gay_share`를 하면 그 파일이 내보낸 것을 다른 스크립트가 `가져오기` 없이 씁니다. `gay_define`에 적는 타입에도 쓸 수 있습니다.

C의 포인터는 스크립트에 넘길 수 없습니다. 대신 번호를 넘기고 게익체로 감쌉니다.

```gay
// 공용.gay
내보내기 게익체 몬스터 {
    내부 번호: 게이숫자

    몬스터(나, 번호: 게이숫자) {
        나.번호 = 번호
    }

    때리기(나, 피해: 게이숫자) {
        게임.때리기(나.번호, 피해)
    }
}
```

```c
gay_define(vm, "게임.때리기", "(번호: 게이숫자, 피해: 게이숫자) => 보추", hit, game);
gay_share(vm, "공용.gay");
gay_run(vm, "main.gay");  // 몬스터(3):때리기(10)
```

## 실행 멈추기

`gay_stop`은 실행 중인 스크립트를 멈춥니다. 다른 스레드에서 호출해도 됩니다. 스크립트가 `시도`로 막을 수 없습니다. 멈춘 `gay_run`과 `gay_call`은 `false`를 반환합니다. VM은 그 뒤에도 계속 쓸 수 있습니다.

## 스크립트가 할 수 있는 일

스크립트는 화면에 쓰고 입력을 받을 수 있습니다. 파일을 고치거나 네트워크를 쓰지는 못합니다. 그 밖의 일은 직접 준 함수로만 합니다. 출력은 `gay_onPrint`로 받을 수 있습니다.

남이 만든 스크립트는 `gay_addFile`로 넣고, 오래 걸리면 `gay_stop`으로 멈춥니다. 메모리를 얼마나 쓰는지는 제한하지 않습니다.

## 스레드와 기계어

VM끼리는 아무것도 함께 쓰지 않습니다. 스레드마다 VM을 만들어 동시에 돌려도 됩니다. VM 하나를 여러 스레드에서 동시에 쓰면 안 됩니다. 스레드의 스택은 1MB면 넉넉합니다.

`gay_useNative`를 하면 그 뒤에 실행하는 파일을 모두 기계어로 바꿉니다. 실행할 수 있는 메모리를 주지 않는 환경에서는 인터프리터로 실행합니다. iOS가 그렇습니다.

모든 함수의 설명은 [gaylang.h](https://github.com/sbi-n/gaylang/blob/main/include/gaylang.h)에 있습니다.
