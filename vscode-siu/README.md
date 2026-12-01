# Siu Language for VS Code

Siu 编译器（`D:\Siu`）配套的 VSCode 语法扩展：`.siu` 文件高亮、括号/注释、代码片段。

## 功能

- 13 个关键字：`let fn if else while for in return break continue import export as`
- 保留字面量/逻辑词：`true false nil and or not`
- 位运算符：`& | ^ ~ << >>`（与 `+ - * / % .. == != < <= > >= !` 一同高亮）
- 数字：十进制/十六进制/二进制、下划线分隔、浮点与指数
- 字符串：单/双引号、转义（含 `\u{XXXX}`）、跨行字符串
- 注释：`//`、`#`、`/* ... */`
- 内置函数：`print println eprint eprintln len type str int float range assert error`
- 内置模块名：`math str list map io fs path json time rand env hash re os fmt test diag`
- `fn`/`let`/`for` 声明名、函数调用、字段访问、map 键的区分
- 代码片段：`fn` `fnx` `let` `if` `ife` `while` `forin` `import` `expfn` `map` `list`
- 注释开关、括号自动闭合、缩进规则

## 目录

```text
vscode-siu/
  package.json
  language-configuration.json
  syntaxes/siu.tmLanguage.json
  snippets/siu.json
  README.md
```

## 安装

### 方式一：VSIX

```powershell
code --install-extension D:\Siu\vscode-siu\siu-language-0.1.0.vsix
```

### 方式二：直接放扩展目录

把整个 `vscode-siu` 文件夹复制为：

```text
%USERPROFILE%\.vscode\extensions\siu-language-0.1.0
```

重启 VSCode 后打开任意 `.siu` 文件，右下角语言模式应显示 `Siu`。

## 边界（不虚假宣称）

- 这是 **TextMate 语法高亮**，不是 Language Server：不做语义分析、跳转、补全、诊断。
- 模块内成员（如 `str.split`、`math.sqrt`）的成员名按普通属性高亮，未逐个建方法表。
- 词法错误（非法转义、数字后紧跟标识符等）由 `siu check`/`siu run` 报，编辑器不重复实现一套诊断。
- 当前只注册 `.siu`；`.siuc` 是字节码产物，不按源码高亮。
