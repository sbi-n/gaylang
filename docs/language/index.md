---
order: 2
---

# 문법

문법은 TypeScript와 비슷합니다. 가장 크게 다른 것은 키워드입니다.

| TypeScript | gay-lang |
| --- | --- |
| `let` `const` | `조이고` `쪼이고` |
| `function` `return` | `게이함수` `반환` |
| `if` `else if` `else` | `만약` `또는` `그 외` |
| `for` `while` | `팡팡` `앙앙` |
| `break` `continue` | `중단` `계속` |
| `true` `false` `null` | `찐` `구라` `보추` |
| `try` `catch` `finally` | `시도` `처리` `결국` |
| `class` `extends` `private` | `게익체` `확장` `내부` |
| `import` `export` | `가져오기` `내보내기` |
| `type` `readonly` | `유형` `리드온리` |
| `keyof` `typeof` `infer` | `키오브` `타입오브` `인퍼` |

## 세미콜론

줄이 바뀌면 문장이 끝납니다. 세미콜론은 한 줄에 여러 문장을 쓸 때만 필요합니다.

```gay
조이고 a = 1; 조이고 b = 2
print(a + b)  // 3
```

긴 식은 여러 줄에 나눠 씁니다. 줄이 연산자로 끝나거나 다음 줄이 연산자로 시작하면 이어진 식으로 봅니다.

```gay
쪼이고 합 = 10
    - 2
    + 1
print(합)  // 9
```

## 주석

```gay
조이고 a = 1  // 한 줄 주석
/* 여러 줄
   주석 */
```
