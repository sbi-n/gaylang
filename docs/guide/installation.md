---
order: 1
---

# 설치

[릴리즈 페이지](https://github.com/sbi-n/gaylang/releases/latest)에서 파일을 내려받아 압축을 풉니다. 따로 설치할 것은 없습니다.

| 운영체제 | 파일 |
| --- | --- |
| macOS 14 이상 (Apple Silicon) | `gay_lang-macos-aarch64.tar.xz` |
| 리눅스 (x86-64) | `gay_lang-linux-x86_64.tar.xz` |
| 윈도우 10 이상 (x86-64) | `gay_lang-windows-x86_64.tar.gz` |

터미널에서 바로 받을 수도 있습니다.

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

macOS에서는 브라우저로 받은 파일의 실행이 막히기도 합니다. 그럴 때는 이 명령을 한 번 실행합니다.

```sh
xattr -d com.apple.quarantine gay_lang
```

## 직접 빌드하기

CMake 3.25 이상과 C++23 컴파일러가 필요합니다.

```sh
git clone https://github.com/sbi-n/gaylang
cd gaylang
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```
