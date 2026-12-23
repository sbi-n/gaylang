---
# https://vitepress.dev/reference/default-theme-home-page
layout: home

hero:
  name: "gay-lang"
  text: "게이들이 쓰는 언어"
  actions:
    - theme: brand
      text: 시작하기
      link: /guide/installation
    - theme: alt
      text: 문법
      link: /language/

features:
  - title: 타입
    details: TypeScript에서 쓰던 타입 기능이 대부분 있습니다. 제네릭도 되고 조건부 타입도 됩니다.
  - title: 테이블
    details: 배열도 맵도 레코드도 테이블 하나로 다룹니다. Luau에서 가져온 방식입니다.
  - title: 게이티브
    details: 함수 앞에 @게이티브를 붙이면 기계어로 바꿔 실행합니다.
  - title: 임베딩
    details: C나 C++로 만든 프로그램에 넣어 쓸 수 있습니다.
---

## 예제

```gay
유형 손님 = { 이름: 게이문자열, 나이?: 게이숫자 }

게이함수 소개(누구: 손님) {
    만약 (누구.나이 == 보추) {
        반환 `${누구.이름}: 나이 비밀`
    }
    반환 `${누구.이름}: ${누구.나이}살`
}

print(소개({ 이름: "철수", 나이: 20 }))  // 철수: 20살
print(소개({ 이름: "영희" }))  // 영희: 나이 비밀
```
