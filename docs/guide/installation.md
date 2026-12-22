---
order: 1
---

# 설치

[릴리즈 페이지](https://github.com/sbi-n/gaylang/releases/latest)에서 파일을 받아 압축을 푼다. `gay_lang` 하나가 나온다. 따로 설치할 것은 없다.

| 운영체제 | 파일 |
| --- | --- |
| macOS 14 이상, 애플 실리콘 | `gay_lang-macos-aarch64.tar.xz` |
| 리눅스, x86-64 | `gay_lang-linux-x86_64.tar.xz` |
| 윈도우 10 이상, x86-64 | `gay_lang-windows-x86_64.tar.gz` |

터미널에서는 이렇게 받는다.

::: code-group

```sh [macOS]
curl -L https://github.com/sbi-n/gaylang/releases/latest/download/gay_lang-macos-aarch64.tar.xz | tar -xJ
./gay_lang help
```

```sh [리눅스]
curl -L https://github.com/sbi-n/gaylang/releases/latest/download/gay_lang-linux-x86_64.tar.xz | tar -xJ
./gay_lang help
```

```sh [윈도우]
curl.exe -LO https://github.com/sbi-n/gaylang/releases/latest/download/gay_lang-windows-x86_64.tar.gz
tar -xf gay_lang-windows-x86_64.tar.gz
.\gay_lang help
```

:::

macOS에서 브라우저로 받은 파일이 막히면 한 번만 풀어 준다.

```sh
xattr -d com.apple.quarantine gay_lang
```

## 직접 빌드하기

CMake 3.25와 C++23 컴파일러가 필요하다.

```sh
git clone https://github.com/sbi-n/gaylang
cd gaylang
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```
