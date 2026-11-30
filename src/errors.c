/* Siu 错误码目录（单一事实来源，docs/03 §3）
 * 71 个 SIU-E + 4 个 SIU-W，共 75 条；按码字符串升序排列，便于 explain --list。
 * 本文件不做任何渲染，只提供结构化记录。
 */
#include "errors.h"

#include <string.h>

/* ---- E01xx 词法 lex ---- */
static const char *e0101_causes[] = {
    "源码里出现了词法不认识的字符，例如 “@” “$” 或非 ASCII 标识符字符",
};
static const char *e0101_fixes[] = {
    "变量名只用英文字母、数字与下划线，且不以数字开头",
    "需要特殊符号时改用语言内建的运算符（例如字符串拼接用 “..”）",
};
static const char *e0101_related[] = { SIU_E0106, SIU_E0201 };

static const char *e0102_causes[] = {
    "字符串开了引号之后一直没有写结束引号",
    "结束引号不小心打成了中文引号 “”",
};
static const char *e0102_fixes[] = {
    "在字符串末尾补上英文双引号 \"",
    "检查是不是把换行写进了字符串（换行要用转义 \\n）",
};
static const char *e0102_related[] = { SIU_E0103, SIU_E0203 };

static const char *e0103_causes[] = {
    "字符串里写了未登记的反斜杠转义",
};
static const char *e0103_fixes[] = {
    "合法转义只有 \\n \\t \\r \\\\ \\\" \\'",
    "要表示字面反斜杠请写两个反斜杠",
};
static const char *e0103_related[] = { SIU_E0102 };

static const char *e0104_causes[] = {
    "数字字面量写法不合法，例如小数点后没有数字、两个小数点",
};
static const char *e0104_fixes[] = {
    "小数必须两侧都有数字：写 1.0 而不是 1.；写 0.5 而不是 .5",
    "数字中间不要加空格或下划线",
};
static const char *e0104_related[] = { SIU_E0108 };

static const char *e0105_causes[] = {
    "块注释 /* 开了之后一直没有写 */ 闭合",
};
static const char *e0105_fixes[] = {
    "在注释结束处补上 */",
    "临时注释大段代码时用单行 // 注释更不容易漏闭合",
};
static const char *e0105_related[] = { SIU_E0203, SIU_E0205 };

static const char *e0106_causes[] = {
    "文件不是合法的 UTF-8 编码（常见于 Windows 记事本存成 GBK）",
};
static const char *e0106_fixes[] = {
    "用编辑器把文件重新保存为 UTF-8 编码",
    "Windows 记事本另存为时编码选择 UTF-8",
};
static const char *e0106_related[] = { SIU_E0601 };

static const char *e0107_causes[] = {
    "标识符（变量名/函数名）超过了 255 个字符",
};
static const char *e0107_fixes[] = {
    "缩短命名，用有意义的短名",
    "把长名字拆成多行短变量",
};
static const char *e0107_related[] = { SIU_E0401 };

static const char *e0108_causes[] = {
    "整数字面量超出 64 位有符号整数范围（约 ±9.2×10^18）",
};
static const char *e0108_fixes[] = {
    "改用 float 写法（写成 1.0 的形式）",
    "把数字拆成多次计算，或确认是否真的需要这么大的数",
};
static const char *e0108_related[] = { SIU_E0511 };

/* ---- E02xx 语法 parse ---- */
static const char *e0201_causes[] = {
    "当前位置出现了语法上不应该出现的 token",
};
static const char *e0201_fixes[] = {
    "检查上一行是不是少了分号或右括号",
    "此处应该是一条语句或表达式的开头",
};
static const char *e0201_related[] = { SIU_E0202, SIU_E0210 };

static const char *e0202_causes[] = {
    "解析器此处期望某个符号，却读到了另一个 token",
};
static const char *e0202_fixes[] = {
    "把期望的符号补到对应位置",
    "对照报错给出的两端 token 检查代码",
};
static const char *e0202_related[] = { SIU_E0201, SIU_E0205 };

static const char *e0203_causes[] = {
    "文件读完了，但还有结构没有闭合（括号/块/字符串）",
};
static const char *e0203_fixes[] = {
    "按提示补上缺少的结束符号",
    "检查最近打开的 { ( 或 \" 是否忘记关闭",
};
static const char *e0203_related[] = { SIU_E0205, SIU_E0102, SIU_E0105 };

static const char *e0204_causes[] = {
    "赋值号左边不是能被赋值的目标（字面量、运算结果不能被赋值）",
};
static const char *e0204_fixes[] = {
    "只能给变量、列表下标或 map 字段赋值",
    "想更新值请写 let 重新绑定",
};
static const char *e0204_related[] = { SIU_E0512 };

static const char *e0205_causes[] = {
    "开括号之后没有写对应的闭括号",
};
static const char *e0205_fixes[] = {
    "按 note 指出的开括号位置补上对应的闭括号",
};
static const char *e0205_related[] = { SIU_E0203, SIU_E0202 };

static const char *e0206_causes[] = {
    "同一个函数里两个参数用了相同的名字",
};
static const char *e0206_fixes[] = {
    "把后一个参数改个不同的名字",
};
static const char *e0206_related[] = { SIU_E0302 };

static const char *e0207_causes[] = {
    "把语言保留字（let/fn/if/for 等）当成了变量名",
};
static const char *e0207_fixes[] = {
    "换一个名字，或在原词后加下划线，例如 let_",
};
static const char *e0207_related[] = { SIU_E0301 };

static const char *e0208_causes[] = {
    "写 for 循环时漏掉了 in 关键字",
};
static const char *e0208_fixes[] = {
    "正确模板：for x in list { ... }",
};
static const char *e0208_related[] = { SIU_E0513 };

static const char *e0209_causes[] = {
    "fn 关键字后面直接跟了参数列表，没有函数名",
};
static const char *e0209_fixes[] = {
    "命名函数：fn 名字(参数) { ... }",
    "匿名函数写作 fn (参数) { ... }",
};
static const char *e0209_related[] = { SIU_E0211 };

static const char *e0210_causes[] = {
    "一条语句以二元运算符（+ - * 等）开头",
};
static const char *e0210_fixes[] = {
    "把运算符移到上一行行尾，让表达式连成一条",
};
static const char *e0210_related[] = { SIU_E0201 };

static const char *e0211_causes[] = {
    "在需要表达式的位置写了一个裸代码块 {}",
};
static const char *e0211_fixes[] = {
    "要把块当值用时包一层函数：fn () { ... }()",
};
static const char *e0211_related[] = { SIU_E0209 };

static const char *e0212_causes[] = {
    "map 字面量的键不是字符串或标识符",
};
static const char *e0212_fixes[] = {
    "正确写法：{\"key\": value} 或 {key: value}",
};
static const char *e0212_related[] = { SIU_E0504 };

static const char *e0213_causes[] = {
    "import 后面跟了不认识的内容",
};
static const char *e0213_fixes[] = {
    "import 后面只能是字符串路径，或 math/str/list 等内置模块名",
};
static const char *e0213_related[] = { SIU_E0306 };

/* ---- E03xx 语义 resolve ---- */
static const char *e0301_causes[] = {
    "用了一个从来没有声明过的名字",
};
static const char *e0301_fixes[] = {
    "先用 let 声明这个变量再使用",
    "若提示了相近名，按提示改拼写",
};
static const char *e0301_related[] = { SIU_E0302, SIU_E0310 };

static const char *e0302_causes[] = {
    "在同一个作用域里用 let 声明了两次同名变量",
};
static const char *e0302_fixes[] = {
    "第二次直接赋值，不要再写 let",
    "或把后一个变量改名",
};
static const char *e0302_related[] = { SIU_E0206, SIU_W0303 };

static const char *e0303_causes[] = {
    "break 写在了循环外面",
};
static const char *e0303_fixes[] = {
    "把 break 移进 for 循环体",
    "想提前结束函数请用 return",
};
static const char *e0303_related[] = { SIU_E0304, SIU_E0305 };

static const char *e0304_causes[] = {
    "continue 写在了循环外面",
};
static const char *e0304_fixes[] = {
    "把 continue 移进 for 循环体",
};
static const char *e0304_related[] = { SIU_E0303 };

static const char *e0305_causes[] = {
    "return 写在了函数外面（模块顶层）",
};
static const char *e0305_fixes[] = {
    "顶层不能 return，把逻辑包进 fn 里",
};
static const char *e0305_related[] = { SIU_E0303 };

static const char *e0306_causes[] = {
    "import 的模块路径不存在，或不在允许的模块白名单里",
};
static const char *e0306_fixes[] = {
    "检查文件路径拼写与已搜索目录",
    "内置模块白名单：math str list map io fs path json time rand env hash re os fmt test diag",
};
static const char *e0306_related[] = { SIU_E0213, SIU_E0307 };

static const char *e0307_causes[] = {
    "两个或多个模块互相 import，形成了循环",
};
static const char *e0307_fixes[] = {
    "把共用的类型与函数抽到第三个公共模块",
    "打破其中一条 import 边",
};
static const char *e0307_related[] = { SIU_E0306 };

static const char *e0308_causes[] = {
    "export 后面跟的不是 fn 或 let 声明",
};
static const char *e0308_fixes[] = {
    "export 只能用于导出函数或常量：export fn f() {} / export let x = 1",
};
static const char *e0308_related[] = { SIU_E0311, SIU_E0310 };

static const char *e0310_causes[] = {
    "通过模块访问了一个该模块没有导出的名字",
};
static const char *e0310_fixes[] = {
    "在被访问模块里给该声明补 export",
    "从 note 列出的真实导出名里选正确的那个",
};
static const char *e0310_related[] = { SIU_E0308, SIU_E0301 };

static const char *e0311_causes[] = {
    "export 写在了函数体或块内部",
};
static const char *e0311_fixes[] = {
    "把 export 声明移到模块顶层",
};
static const char *e0311_related[] = { SIU_E0308 };

static const char *e0312_causes[] = {
    "import 引入的名字和本模块已有声明撞名",
};
static const char *e0312_fixes[] = {
    "用 as 起别名：import str as strlib",
    "或改名其中一边",
};
static const char *e0312_related[] = { SIU_E0302 };

static const char *e0313_causes[] = {
    "fs.write_bytes 的 bytes 列表里有元素不是 int，或取值不在 0..255",
};
static const char *e0313_fixes[] = {
    "用 list<int> 且每项 0..255；写文本请用 fs.write_text",
};
static const char *e0313_related[] = { SIU_E0604, SIU_E0501 };

static const char *e0314_causes[] = {
    "str.chr(n) 的 n 不是 int，或 <0，或 >0x10FFFF，或落在代理区 0xD800..0xDFFF",
};
static const char *e0314_fixes[] = {
    "用 str.chr(0x4F60) 而非负数/代理区值",
};
static const char *e0314_related[] = { SIU_E0501, SIU_E0503 };

/* ---- E04xx 编译限制 compile ---- */
static const char *e0401_causes[] = {
    "一个函数里的局部变量数量超过了 65535 个",
};
static const char *e0401_fixes[] = {
    "把大函数拆成几个小函数",
};
static const char *e0401_related[] = { SIU_E0402, SIU_E0403 };

static const char *e0402_causes[] = {
    "整个程序的常量数量超过了 1048576 个",
};
static const char *e0402_fixes[] = {
    "把数据挪到外部文件运行时读取，或拆分源文件",
};
static const char *e0402_related[] = { SIU_E0401 };

static const char *e0403_causes[] = {
    "函数过长导致跳转指令距离超过上限",
};
static const char *e0403_fixes[] = {
    "拆分巨型函数",
};
static const char *e0403_related[] = { SIU_E0401 };

static const char *e0404_causes[] = {
    "诊断条数超过了单次编译允许渲染的上限",
};
static const char *e0404_fixes[] = {
    "先修掉已列出的错误再重新编译",
    "可用 --max-errors 调整一次显示多少条",
};
static const char *e0404_related[] = { SIU_E0701 };

static const char *e0405_causes[] = {
    "该构造尚未被原生后端（--emit=native）代码生成器实现",
};
static const char *e0405_fixes[] = {
    "暂用 siu run（解释器/容器路径）运行该样例",
    "或在原生后端为该构造补齐 x86-64 代码生成",
};
static const char *e0405_related[] = { SIU_E0403 };

/* ---- E05xx 运行期 runtime ---- */
static const char *e0501_causes[] = {
    "用 “+” 拼接了字符串与数字",
    "int 与 float 直接混用做算术",
};
static const char *e0501_fixes[] = {
    "拼接字符串：str(a) .. str(b)",
    "统一数值类型：float(a) + b",
};
static const char *e0501_related[] = { SIU_E0510, SIU_E0515 };

static const char *e0502_causes[] = {
    "除法或取模的右操作数算出来是 0",
};
static const char *e0502_fixes[] = {
    "除之前先判断分母是否为 0",
};
static const char *e0502_related[] = { SIU_E0511 };

static const char *e0503_causes[] = {
    "下标超出了列表/字符串的有效范围",
};
static const char *e0503_fixes[] = {
    "访问前先检查下标是否在 0..len-1 内",
    "用 len() 获取长度",
};
static const char *e0503_related[] = { SIU_E0514 };

static const char *e0504_causes[] = {
    "用了一个 map 里不存在的键",
};
static const char *e0504_fixes[] = {
    "用 map.has(m, k) 先判断",
    "按 note 给出的相近键改正拼写",
};
static const char *e0504_related[] = { SIU_E0310, SIU_E0514 };

static const char *e0505_causes[] = {
    "在不是函数的值后面加了括号调用",
};
static const char *e0505_fixes[] = {
    "检查是不是把变量名写错了",
    "确认括号前面确实是 fn 类型的值",
};
static const char *e0505_related[] = { SIU_E0506, SIU_E0301 };

static const char *e0506_causes[] = {
    "调用函数时传的参数个数和声明不一致",
};
static const char *e0506_fixes[] = {
    "按 note 指出的第几个参数补齐或删掉多余实参",
    "对照函数签名核对参数个数",
};
static const char *e0506_related[] = { SIU_E0505, SIU_E0515 };

static const char *e0507_causes[] = {
    "在某类型上访问了不存在的字段",
};
static const char *e0507_fixes[] = {
    "按 note 给出的相近字段改正",
    "确认对象是不是你以为的那个类型",
};
static const char *e0507_related[] = { SIU_E0504, SIU_E0514 };

static const char *e0508_causes[] = {
    "assert 的条件在运行时是 false",
};
static const char *e0508_fixes[] = {
    "按消息里的表达式定位，检查前置数据",
    "若是测试失败，按期望修正实现或测试",
};
static const char *e0508_related[] = { SIU_E0509, SIU_E0510 };

static const char *e0509_causes[] = {
    "程序主动调用了 error() / test.fail()",
};
static const char *e0509_fixes[] = {
    "这是作者有意终止程序的路径，按消息排查业务逻辑",
};
static const char *e0509_related[] = { SIU_E0508 };
/* E0509 help_policy = none：这是作者意图，不教用户去掉 error() */

static const char *e0510_causes[] = {
    "if/while/谓词要求 bool，但给了其他类型",
};
static const char *e0510_fixes[] = {
    "比较产生 bool：x == true、x != nil、len(x) > 0",
};
static const char *e0510_related[] = { SIU_E0501, SIU_E0515 };

static const char *e0511_causes[] = {
    "整数运算结果超出了 64 位范围",
};
static const char *e0511_fixes[] = {
    "改用 float 计算",
    "运算前先估算并检查边界",
};
static const char *e0511_related[] = { SIU_E0108, SIU_E0502 };

static const char *e0512_causes[] = {
    "试图按下标给字符串的某个字符赋值",
};
static const char *e0512_fixes[] = {
    "字符串不可变，用切片拼接出一个新字符串",
};
static const char *e0512_related[] = { SIU_E0204 };

static const char *e0513_causes[] = {
    "for 遍历了一个不可迭代的值",
};
static const char *e0513_fixes[] = {
    "可迭代的只有 list 与 str；map 请先 map.keys(m)",
};
static const char *e0513_related[] = { SIU_E0208, SIU_E0515 };

static const char *e0514_causes[] = {
    "在 nil 上取字段、下标或调用",
};
static const char *e0514_fixes[] = {
    "使用前先判空：if x != nil { ... }",
};
static const char *e0514_related[] = { SIU_E0503, SIU_E0504 };

static const char *e0515_causes[] = {
    "标准库函数收到了类型不对或取值不合法的参数",
};
static const char *e0515_fixes[] = {
    "按消息给出的“第几个参数/期望什么类型/实际什么类型”修正调用",
    "需要转换时用 str()/int()/float()",
};
static const char *e0515_related[] = { SIU_E0506, SIU_E0510 };

static const char *e0516_causes[] = {
    "递归调用层数超过了虚拟机上限",
};
static const char *e0516_fixes[] = {
    "把递归改写成循环 + 栈",
    "检查递归是否缺少终止条件",
};
static const char *e0516_related[] = { SIU_E0519 };

static const char *e0517_causes[] = {
    "把 NaN 或无穷大的 float 转成了 int",
};
static const char *e0517_fixes[] = {
    "转换前用 math.is_nan / math.is_inf 判断",
};
static const char *e0517_related[] = { SIU_E0515 };

static const char *e0518_causes[] = {
    "json.parse 收到的文本不是合法 JSON",
};
static const char *e0518_fixes[] = {
    "按消息给出的行列定位到出错位置",
    "检查逗号、引号、括号是否配对",
};
static const char *e0518_related[] = { SIU_E0102, SIU_E0205 };

static const char *e0519_causes[] = {
    "程序执行步数超过了安全上限（通常是死循环）",
};
static const char *e0519_fixes[] = {
    "检查循环是否有退出条件",
    "确认无死循环后可用 --max-steps=0 关闭上限",
};
static const char *e0519_related[] = { SIU_E0516 };

static const char *e0520_causes[] = {
    "<< / >> 的右操作数不在 0..63 内（SiU 的 int 是 64 位）",
};
static const char *e0520_fixes[] = {
    "SiU 的 int 是 64 位；位移量 >= 64 未定义，按契约报错",
};
static const char *e0520_related[] = { SIU_E0501 };

/* ---- E06xx 磁盘/IO io ---- */
static const char *e0601_causes[] = {
    "文件不存在，或当前用户没有读取权限",
};
static const char *e0601_fixes[] = {
    "检查路径拼写、相对路径基准目录与文件权限",
};
static const char *e0601_related[] = { SIU_E0602, SIU_E0604 };

static const char *e0602_causes[] = {
    "文件打开成功但读取中途失败",
};
static const char *e0602_fixes[] = {
    "检查文件是否被其他程序独占占用",
    "确认磁盘与权限正常",
};
static const char *e0602_related[] = { SIU_E0601, SIU_E0603 };

static const char *e0603_causes[] = {
    "写入文件失败（目录不存在、磁盘满、只读）",
};
static const char *e0603_fixes[] = {
    "确认目标目录存在且可写",
};
static const char *e0603_related[] = { SIU_E0602, SIU_E0604 };

static const char *e0604_causes[] = {
    "路径本身不合法（是目录当文件用、含非法字符、跨盘移动等）",
};
static const char *e0604_fixes[] = {
    "检查路径指向的到底是文件还是目录",
    "去掉路径中的非法字符",
};
static const char *e0604_related[] = { SIU_E0601, SIU_E0603 };

/* ---- E07xx 命令行 cli ---- */
static const char *e0701_causes[] = {
    "命令行里出现了这个子命令不认识的选项",
};
static const char *e0701_fixes[] = {
    "用 siu help 查看该子命令支持的全部选项",
};
static const char *e0701_related[] = { SIU_E0704, SIU_E0702 };

static const char *e0702_causes[] = {
    "某个选项后面缺少了它必须带的参数",
};
static const char *e0702_fixes[] = {
    "按用法提示补上参数",
};
static const char *e0702_related[] = { SIU_E0701 };

static const char *e0703_causes[] = {
    "两个不能同时使用的选项一起出现了",
};
static const char *e0703_fixes[] = {
    "按提示二选一",
};
static const char *e0703_related[] = { SIU_E0701 };

static const char *e0704_causes[] = {
    "第一个位置参数不是已知的子命令",
};
static const char *e0704_fixes[] = {
    "可用子命令见 siu help 输出",
};
static const char *e0704_related[] = { SIU_E0701 };

/* ---- E08xx 字节码 bytecode ---- */
static const char *e0801_causes[] = {
    "给虚拟机的文件开头不是 Siu 字节码魔数（可能是别的文件）",
};
static const char *e0801_fixes[] = {
    "先用 siu build 编译出 .sioc 文件再运行",
};
static const char *e0801_related[] = { SIU_E0802, SIU_E0804 };

static const char *e0802_causes[] = {
    "字节码版本号与当前解释器支持的版本不一致",
};
static const char *e0802_fixes[] = {
    "用当前版本的 siu 重新编译",
    "或升级解释器",
};
static const char *e0802_related[] = { SIU_E0801 };

/* E0803 help_policy = none：只剩重编译，放 note 里说 */
static const char *e0803_causes[] = {
    "字节码的 CRC32 校验和不符，文件内容被改过或损坏",
};
static const char *e0803_fixes[] = {
    "用 siu build 重新编译生成新的 .sioc 文件",
};
static const char *e0803_related[] = { SIU_E0804 };

static const char *e0804_causes[] = {
    "字节码内部结构越界/字段非法，文件已损坏",
};
static const char *e0804_fixes[] = {
    "用 siu build 重新编译",
};
static const char *e0804_related[] = { SIU_E0803, SIU_E0801 };

/* ---- E9000 内部 internal ---- */
/* E9000 help_policy = none：不是用户代码问题 */
static const char *e9000_causes[] = {
    "解释器自身遇到了未预期的内部状态（这不是你的代码问题）",
};
static const char *e9000_fixes[] = {
    "带上最小复现命令向作者报告该内部错误编号",
};
static const char *e9000_related[] = { SIU_E0404 };

/* ---- W03xx 警告 resolve ---- */
static const char *w0301_causes[] = {
    "let 声明了变量但之后从来没有读过它",
};
static const char *w0301_fixes[] = {
    "删掉这个没用的声明，或真正使用它",
    "有意忽略时把名字改成下划线开头，例如 _x",
};
static const char *w0301_related[] = { SIU_W0303 };

static const char *w0302_causes[] = {
    "某条语句前面已经 return 了，永远执行不到",
};
static const char *w0302_fixes[] = {
    "删掉这段死代码，或把它移到 return 之前",
};
static const char *w0302_related[] = { SIU_E0305 };

static const char *w0303_causes[] = {
    "内层声明的变量和外层同名，读到的会是内层那个",
};
static const char *w0303_fixes[] = {
    "改名内层变量让代码意图更清晰",
};
static const char *w0303_related[] = { SIU_E0302, SIU_W0301 };

/* ---- W0901 运行期警告 runtime ---- */
static const char *w0901_causes[] = {
    "程序运行时主动调用了 diag.warn()",
};
static const char *w0901_fixes[] = {
    "按消息内容处理业务告警",
};
static const char *w0901_related[] = { SIU_E0509 };

/* ---- 总表：严格按码字符串升序 ---- */
static const ErrorInfo kErrors[76] = {
    { SIU_E0101, "lex", "非法字符",
      "无法识别的字符 “{char}”（U+{code}）",
      e0101_causes, 1, e0101_fixes, 2, e0101_related, 2, "always" },
    { SIU_E0102, "lex", "字符串未闭合",
      "字符串没有结束引号",
      e0102_causes, 2, e0102_fixes, 2, e0102_related, 2, "always" },
    { SIU_E0103, "lex", "非法转义",
      "字符串里的转义 “{esc}” 无效",
      e0103_causes, 1, e0103_fixes, 2, e0103_related, 1, "always" },
    { SIU_E0104, "lex", "非法数字字面量",
      "数字字面量 “{text}” 写法不对",
      e0104_causes, 1, e0104_fixes, 2, e0104_related, 1, "always" },
    { SIU_E0105, "lex", "块注释未闭合",
      "块注释没有闭合（缺少 “*/”）",
      e0105_causes, 1, e0105_fixes, 2, e0105_related, 2, "always" },
    { SIU_E0106, "lex", "源码不是合法 UTF-8",
      "源码文件不是合法的 UTF-8（第 {offset} 字节）",
      e0106_causes, 1, e0106_fixes, 2, e0106_related, 1, "always" },
    { SIU_E0107, "lex", "标识符过长",
      "标识符过长（{n} 个字符，上限 255）",
      e0107_causes, 1, e0107_fixes, 2, e0107_related, 1, "always" },
    { SIU_E0108, "lex", "整数字面量溢出",
      "整数字面量 “{text}” 超出 64 位整数范围",
      e0108_causes, 1, e0108_fixes, 2, e0108_related, 1, "always" },

    { SIU_E0201, "parse", "意外的 token",
      "这里不应该出现 “{token}”",
      e0201_causes, 1, e0201_fixes, 2, e0201_related, 2, "always" },
    { SIU_E0202, "parse", "期望符号不符",
      "期望 “{expected}”，却遇到 “{found}”",
      e0202_causes, 1, e0202_fixes, 2, e0202_related, 2, "always" },
    { SIU_E0203, "parse", "文件意外结束",
      "文件在这里意外结束：还缺少 “{expected}”",
      e0203_causes, 1, e0203_fixes, 2, e0203_related, 3, "always" },
    { SIU_E0204, "parse", "非法赋值目标",
      "不能给 {desc} 赋值",
      e0204_causes, 1, e0204_fixes, 2, e0204_related, 1, "always" },
    { SIU_E0205, "parse", "括号未闭合",
      "“{open}” 没有闭合",
      e0205_causes, 1, e0205_fixes, 1, e0205_related, 2, "always" },
    { SIU_E0206, "parse", "参数重名",
      "参数 “{name}” 重复",
      e0206_causes, 1, e0206_fixes, 1, e0206_related, 1, "always" },
    { SIU_E0207, "parse", "保留字用作标识符",
      "“{name}” 是保留字，不能当变量名",
      e0207_causes, 1, e0207_fixes, 1, e0207_related, 1, "always" },
    { SIU_E0208, "parse", "for 循环缺少 in",
      "for 循环缺少 “in”",
      e0208_causes, 1, e0208_fixes, 1, e0208_related, 1, "always" },
    { SIU_E0209, "parse", "fn 后缺少函数名",
      "fn 后面缺少函数名",
      e0209_causes, 1, e0209_fixes, 2, e0209_related, 1, "always" },
    { SIU_E0210, "parse", "语句以运算符开头",
      "语句不能以 “{op}” 开头",
      e0210_causes, 1, e0210_fixes, 1, e0210_related, 1, "always" },
    { SIU_E0211, "parse", "裸块不是表达式",
      "代码块 “{}” 不是表达式",
      e0211_causes, 1, e0211_fixes, 1, e0211_related, 1, "always" },
    { SIU_E0212, "parse", "map 键非法",
      "map 的键必须是字符串或标识符，这里是 {type}",
      e0212_causes, 1, e0212_fixes, 1, e0212_related, 1, "always" },
    { SIU_E0213, "parse", "import 内容非法",
      "import 后面只能是字符串路径或内置模块名",
      e0213_causes, 1, e0213_fixes, 1, e0213_related, 1, "always" },

    { SIU_E0301, "resolve", "未定义变量",
      "未定义的变量 “{name}”",
      e0301_causes, 1, e0301_fixes, 2, e0301_related, 2, "always" },
    { SIU_E0302, "resolve", "同作用域重复声明",
      "“{name}” 在当前作用域重复声明",
      e0302_causes, 1, e0302_fixes, 2, e0302_related, 2, "always" },
    { SIU_E0303, "resolve", "break 不在循环",
      "“break” 只能出现在循环里",
      e0303_causes, 1, e0303_fixes, 2, e0303_related, 2, "always" },
    { SIU_E0304, "resolve", "continue 不在循环",
      "“continue” 只能出现在循环里",
      e0304_causes, 1, e0304_fixes, 1, e0304_related, 1, "always" },
    { SIU_E0305, "resolve", "return 不在函数",
      "“return” 只能出现在函数里",
      e0305_causes, 1, e0305_fixes, 1, e0305_related, 1, "always" },
    { SIU_E0306, "resolve", "模块找不到",
      "找不到模块 “{name}”",
      e0306_causes, 1, e0306_fixes, 2, e0306_related, 2, "always" },
    { SIU_E0307, "resolve", "循环引入",
      "检测到循环引入：{chain}",
      e0307_causes, 1, e0307_fixes, 2, e0307_related, 1, "always" },
    { SIU_E0308, "resolve", "export 目标非法",
      "export 只能用于 fn 或 let 声明",
      e0308_causes, 1, e0308_fixes, 1, e0308_related, 2, "always" },
    { SIU_E0310, "resolve", "访问未导出的名字",
      "模块 “{module}” 没有导出 “{name}”",
      e0310_causes, 1, e0310_fixes, 2, e0310_related, 2, "always" },
    { SIU_E0311, "resolve", "export 不在顶层",
      "export 只能写在模块顶层",
      e0311_causes, 1, e0311_fixes, 1, e0311_related, 1, "always" },
    { SIU_E0312, "resolve", "引入绑定名冲突",
      "引入名 “{name}” 与已有声明冲突",
      e0312_causes, 1, e0312_fixes, 2, e0312_related, 1, "always" },
    { SIU_E0313, "runtime", "字节值越界",
      "字节值必须是 0..255 的 int（第 {n} 个元素 = {x}）",
      e0313_causes, 1, e0313_fixes, 1, e0313_related, 2, "always" },
    { SIU_E0314, "runtime", "非法 Unicode 码点",
      "码点必须是 0..0x10FFFF（实际 = {x}）",
      e0314_causes, 1, e0314_fixes, 1, e0314_related, 2, "always" },

    { SIU_E0401, "compile", "局部槽超限",
      "函数 “{fn}” 的局部变量过多（{n}，上限 65535）",
      e0401_causes, 1, e0401_fixes, 1, e0401_related, 2, "always" },
    { SIU_E0402, "compile", "常量池超限",
      "常量过多（{n}，上限 1048576）",
      e0402_causes, 1, e0402_fixes, 2, e0402_related, 1, "always" },
    { SIU_E0403, "compile", "跳转越界",
      "跳转距离过大（{n} 条指令，上限 1048575）",
      e0403_causes, 1, e0403_fixes, 1, e0403_related, 1, "always" },
    { SIU_E0404, "compile", "诊断过多",
      "诊断过多，已停止渲染",
      e0404_causes, 1, e0404_fixes, 2, e0404_related, 1, "none" },
    { SIU_E0405, "compile", "原生后端暂不支持",
      "原生后端（--emit=native）尚未实现该构造：{what}",
      e0405_causes, 1, e0405_fixes, 2, e0405_related, 1, "always" },

    { SIU_E0501, "runtime", "运算符类型不匹配",
      "运算符 “{op}” 不支持 {left} 与 {right}",
      e0501_causes, 2, e0501_fixes, 2, e0501_related, 2, "always" },
    { SIU_E0502, "runtime", "除零",
      "除数为零（{left} / {right}）",
      e0502_causes, 1, e0502_fixes, 1, e0502_related, 1, "always" },
    { SIU_E0503, "runtime", "索引越界",
      "索引 {index} 超出范围（长度 {len}，有效 0..{max}）",
      e0503_causes, 1, e0503_fixes, 2, e0503_related, 1, "always" },
    { SIU_E0504, "runtime", "键不存在",
      "map 里没有键 “{key}”",
      e0504_causes, 1, e0504_fixes, 2, e0504_related, 2, "always" },
    { SIU_E0505, "runtime", "调用非函数",
      "{value_desc} 不是函数，不能调用",
      e0505_causes, 1, e0505_fixes, 2, e0505_related, 2, "always" },
    { SIU_E0506, "runtime", "参数个数不符",
      "函数 “{fn}” 需要 {expected} 个参数，实际传了 {got} 个",
      e0506_causes, 1, e0506_fixes, 2, e0506_related, 2, "always" },
    { SIU_E0507, "runtime", "字段不存在",
      "{type} 上没有字段 “{name}”",
      e0507_causes, 1, e0507_fixes, 2, e0507_related, 2, "always" },
    { SIU_E0508, "runtime", "断言失败",
      "断言失败：{expr_text}",
      e0508_causes, 1, e0508_fixes, 2, e0508_related, 2, "always" },
    { SIU_E0509, "runtime", "显式 error()",
      "程序主动报错：{msg}",
      e0509_causes, 1, e0509_fixes, 1, e0509_related, 1, "none" },
    { SIU_E0510, "runtime", "条件不是 bool",
      "条件必须是 bool，实际是 {type}",
      e0510_causes, 1, e0510_fixes, 1, e0510_related, 2, "always" },
    { SIU_E0511, "runtime", "整数溢出",
      "整数溢出：{a} {op} {b} 超出 64 位范围",
      e0511_causes, 1, e0511_fixes, 2, e0511_related, 2, "always" },
    { SIU_E0512, "runtime", "字符串不可变",
      "字符串不能按下标赋值",
      e0512_causes, 1, e0512_fixes, 1, e0512_related, 1, "always" },
    { SIU_E0513, "runtime", "不可迭代",
      "{type} 不能被 for 遍历",
      e0513_causes, 1, e0513_fixes, 1, e0513_related, 2, "always" },
    { SIU_E0514, "runtime", "对 nil 取字段或索引",
      "nil 上没有字段/索引 “{name}”",
      e0514_causes, 1, e0514_fixes, 1, e0514_related, 2, "always" },
    { SIU_E0515, "runtime", "内建参数类型错误",
      "{fn} 的参数 {n} 必须是 {expected}，实际是 {got}",
      e0515_causes, 1, e0515_fixes, 2, e0515_related, 2, "always" },
    { SIU_E0516, "runtime", "递归过深",
      "调用层数过深（超过 {limit} 层）",
      e0516_causes, 1, e0516_fixes, 2, e0516_related, 1, "always" },
    { SIU_E0517, "runtime", "非有限值不能转换",
      "{value} 不能转换为 int",
      e0517_causes, 1, e0517_fixes, 1, e0517_related, 1, "always" },
    { SIU_E0518, "runtime", "JSON 解析失败",
      "JSON 解析失败：{detail}（第 {line} 行第 {col} 列）",
      e0518_causes, 1, e0518_fixes, 2, e0518_related, 2, "always" },
    { SIU_E0519, "runtime", "指令步数超限",
      "执行步数超过上限 {limit}",
      e0519_causes, 1, e0519_fixes, 2, e0519_related, 1, "always" },
    { SIU_E0520, "runtime", "位移量越界",
      "位移量必须是 0..63 的 int（实际 = {x}）",
      e0520_causes, 1, e0520_fixes, 1, e0520_related, 1, "always" },

    { SIU_E0601, "io", "文件不存在或不可读",
      "无法读取文件 “{path}”",
      e0601_causes, 1, e0601_fixes, 1, e0601_related, 2, "always" },
    { SIU_E0602, "io", "读取失败",
      "读取 “{path}” 失败：{os_error}",
      e0602_causes, 1, e0602_fixes, 2, e0602_related, 2, "always" },
    { SIU_E0603, "io", "写入失败",
      "写入 “{path}” 失败：{os_error}",
      e0603_causes, 1, e0603_fixes, 1, e0603_related, 2, "always" },
    { SIU_E0604, "io", "路径非法",
      "路径 “{path}” 不可用：{os_error}",
      e0604_causes, 1, e0604_fixes, 2, e0604_related, 2, "always" },

    { SIU_E0701, "cli", "未知选项",
      "未知选项 “{arg}”",
      e0701_causes, 1, e0701_fixes, 1, e0701_related, 2, "always" },
    { SIU_E0702, "cli", "缺少参数",
      "{command} 缺少参数 “{what}”",
      e0702_causes, 1, e0702_fixes, 1, e0702_related, 1, "always" },
    { SIU_E0703, "cli", "参数冲突",
      "“{a}” 不能和 “{b}” 一起使用",
      e0703_causes, 1, e0703_fixes, 1, e0703_related, 1, "always" },
    { SIU_E0704, "cli", "未知子命令",
      "未知子命令 “{cmd}”",
      e0704_causes, 1, e0704_fixes, 1, e0704_related, 1, "always" },

    { SIU_E0801, "bytecode", "字节码魔数不符",
      "“{path}” 不是 Siu 字节码文件（魔数不符）",
      e0801_causes, 1, e0801_fixes, 1, e0801_related, 2, "always" },
    { SIU_E0802, "bytecode", "字节码版本不支持",
      "字节码版本 {v} 不受支持（本程序支持 1）",
      e0802_causes, 1, e0802_fixes, 2, e0802_related, 1, "always" },
    { SIU_E0803, "bytecode", "字节码校验失败",
      "字节码校验失败（CRC32 不符，文件可能损坏）",
      e0803_causes, 1, e0803_fixes, 1, e0803_related, 1, "none" },
    { SIU_E0804, "bytecode", "字节码结构损坏",
      "字节码结构损坏：{detail}",
      e0804_causes, 1, e0804_fixes, 1, e0804_related, 2, "always" },

    { SIU_E9000, "internal", "内部错误",
      "Siu 内部错误：{internal_id}",
      e9000_causes, 1, e9000_fixes, 1, e9000_related, 1, "none" },

    { SIU_W0301, "resolve", "局部变量声明后从未使用",
      "变量 “{name}” 声明后从未使用",
      w0301_causes, 1, w0301_fixes, 2, w0301_related, 1, "always" },
    { SIU_W0302, "resolve", "return 之后不可达",
      "这行代码永远不会执行（前面已经 return）",
      w0302_causes, 1, w0302_fixes, 2, w0302_related, 1, "always" },
    { SIU_W0303, "resolve", "遮蔽外层变量",
      "“{name}” 遮蔽了外层的同名变量",
      w0303_causes, 1, w0303_fixes, 1, w0303_related, 2, "always" },
    { SIU_W0901, "runtime", "程序主动警告",
      "{msg}",
      w0901_causes, 1, w0901_fixes, 1, w0901_related, 1, "none" },
};

const ErrorInfo *errors_lookup(const char *code) {
    if (code == NULL) return NULL;
    for (size_t i = 0; i < 75; i++) {
        if (kErrors[i].code != NULL && strcmp(kErrors[i].code, code) == 0) {
            return &kErrors[i];
        }
    }
    return NULL;
}

size_t errors_count(void) {
    return 75;
}

const ErrorInfo *errors_at(size_t index) {
    if (index >= 75) return NULL;
    return &kErrors[index];
}
