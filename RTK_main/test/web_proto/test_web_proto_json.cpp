// web_proto 零分配 JSON 解析器 host 测试：词法、UTF-8、转义、重复键、路径取值、严格整数边界、
// S0 报文样式、深度与 token 溢出、容错 id 预提取与扁平对象流式扫描。纯 host 测试，使用 Unity。
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "unity.h"
#include "web_proto/JsonParser.hpp"

namespace {

using web::JsonDoc;
using web::JsonIdScan;
using web::JsonOptions;
using web::JsonParseStatus;
using web::JsonToken;
using web::JsonType;

constexpr size_t kTokens = 48;

std::array<JsonToken, kTokens> g_tokens{};

JsonParseStatus parseWith(std::string_view text, JsonDoc &doc, const JsonOptions &options)
{
    return web::parseJson(text, std::span<JsonToken>(g_tokens), options, doc);
}

JsonParseStatus parse(std::string_view text, JsonDoc &doc)
{
    return parseWith(text, doc, JsonOptions{});
}

void assertStatus(std::string_view text, JsonParseStatus expected)
{
    JsonDoc doc;
    TEST_ASSERT_EQUAL(static_cast<int>(expected), static_cast<int>(parse(text, doc)));
}

void assertOk(std::string_view text)
{
    assertStatus(text, JsonParseStatus::kOk);
}

void assertSyntax(std::string_view text)
{
    assertStatus(text, JsonParseStatus::kSyntaxError);
}

void assertStr(std::string_view expected, std::string_view actual)
{
    TEST_ASSERT_EQUAL_UINT32(expected.size(), actual.size());
    if (!expected.empty()) {
        TEST_ASSERT_EQUAL_MEMORY(expected.data(), actual.data(), expected.size());
    }
}

// ---------------------------------------------------------------- 词法与类型

void testTokenSizeAndTypes()
{
    static_assert(sizeof(JsonToken) <= 12);
    JsonDoc doc;
    const std::string_view text =
        R"({"o":{},"a":[],"s":"x","n":-1.5e+2,"t":true,"f":false,"z":null})";
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk), static_cast<int>(parse(text, doc)));
    JsonType type = JsonType::kNull;
    const std::array<std::pair<const char *, JsonType>, 7> expected{{
        {"o", JsonType::kObject},
        {"a", JsonType::kArray},
        {"s", JsonType::kString},
        {"n", JsonType::kNumber},
        {"t", JsonType::kBool},
        {"f", JsonType::kBool},
        {"z", JsonType::kNull},
    }};
    for (const auto &entry : expected) {
        const int32_t idx = doc.find(entry.first);
        TEST_ASSERT_TRUE(idx >= 0);
        TEST_ASSERT_TRUE(doc.typeOf(idx, type));
        TEST_ASSERT_EQUAL(static_cast<int>(entry.second), static_cast<int>(type));
    }
    TEST_ASSERT_TRUE(doc.isObject(doc.root()));
    TEST_ASSERT_TRUE(doc.isObject(doc.find("o")));
    TEST_ASSERT_TRUE(doc.isArray(doc.find("a")));
    TEST_ASSERT_TRUE(doc.isString(doc.find("s")));
    TEST_ASSERT_TRUE(doc.isNull(doc.find("z")));
    assertStr("-1.5e+2", doc.raw(doc.find("n")));
    bool flag = false;
    TEST_ASSERT_TRUE(doc.getBool("t", flag));
    TEST_ASSERT_TRUE(flag);
    TEST_ASSERT_TRUE(doc.getBool("f", flag));
    TEST_ASSERT_FALSE(flag);
    TEST_ASSERT_FALSE(doc.getBool("s", flag));
    TEST_ASSERT_FALSE(doc.getBool("missing", flag));
}

void testScalarRoots()
{
    JsonDoc doc;
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk),
                      static_cast<int>(parse("  42 ", doc)));
    TEST_ASSERT_EQUAL(1, static_cast<int>(doc.tokenCount()));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk),
                      static_cast<int>(parse("\"a\"", doc)));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk), static_cast<int>(parse("null", doc)));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk), static_cast<int>(parse("[]", doc)));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk), static_cast<int>(parse("{}", doc)));
    TEST_ASSERT_EQUAL(0, static_cast<int>(doc.childCount(doc.root())));
}

void testEmptyAndWhitespaceOnly()
{
    JsonDoc doc;
    assertSyntax("");
    assertSyntax("   \t\r\n");
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kSyntaxError),
                      static_cast<int>(parse("", doc)));
    TEST_ASSERT_EQUAL(web::kJsonNoToken, doc.root());
    TEST_ASSERT_EQUAL(0, static_cast<int>(doc.tokenCount()));
}

void testSyntaxErrors()
{
    assertSyntax("{");
    assertSyntax("}");
    assertSyntax("[1,]");
    assertSyntax("{\"a\":1,}");
    assertSyntax("{\"a\" 1}");
    assertSyntax("{\"a\":}");
    assertSyntax("{a:1}");
    assertSyntax("{'a':1}");
    assertSyntax("[1 2]");
    assertSyntax("{\"a\":1 \"b\":2}");
    assertSyntax("[1,,2]");
    assertSyntax("tru");
    assertSyntax("trueX");
    assertSyntax("nul");
    assertSyntax("NaN");
    assertSyntax("{\"a\":1}x");
    assertSyntax("{\"a\":1}{}");
    assertSyntax("{\"a\":1},");
    assertSyntax("[1]]");
    assertSyntax("\"abc");
    assertSyntax("{\"a\":\"b}");
}

void testTrailingWhitespaceAllowed()
{
    assertOk("{\"a\":1} \r\n\t ");
    assertOk(" \t\r\n{ \"a\" : [ 1 , 2 ] }");
}

void testNumberGrammar()
{
    assertOk("[0,-0,1,-1,10,0.5,-0.5,1e5,1E5,1e+5,1e-5,1.5e10,123456789012345678901234567890]");
    assertSyntax("[01]");
    assertSyntax("[-01]");
    assertSyntax("[00]");
    assertSyntax("[+1]");
    assertSyntax("[.5]");
    assertSyntax("[1.]");
    assertSyntax("[-]");
    assertSyntax("[1e]");
    assertSyntax("[1e+]");
    assertSyntax("[0x10]");
    assertSyntax("[1x]");
    assertSyntax("[Infinity]");
    assertSyntax("[1.5.5]");
}

void testNestedStructure()
{
    JsonDoc doc;
    const std::string_view text = R"({"a":{"b":{"c":[1,[2,3],{"d":4}]}},"e":5})";
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk), static_cast<int>(parse(text, doc)));
    TEST_ASSERT_EQUAL(2, static_cast<int>(doc.childCount(doc.root())));
    const int32_t c = doc.find("a.b.c");
    TEST_ASSERT_TRUE(doc.isArray(c));
    TEST_ASSERT_EQUAL(3, static_cast<int>(doc.childCount(c)));
    uint32_t value = 0;
    TEST_ASSERT_TRUE(doc.getUInt32("a.b.c", value) == false);
    TEST_ASSERT_TRUE(doc.getUInt32("e", value));
    TEST_ASSERT_EQUAL_UINT32(5, value);
    // 兄弟遍历：子树 O(1) 跳过。
    int32_t child = doc.firstChild(c);
    size_t seen = 0;
    while (child != web::kJsonNoToken) {
        ++seen;
        child = doc.nextSibling(child, c);
    }
    TEST_ASSERT_EQUAL(3, static_cast<int>(seen));
    // 根的第一个子项是 "a"，其兄弟是 "e"。
    const int32_t first = doc.firstChild(doc.root());
    assertStr("a", doc.keyRaw(first));
    const int32_t second = doc.nextSibling(first, doc.root());
    assertStr("e", doc.keyRaw(second));
    TEST_ASSERT_EQUAL(web::kJsonNoToken, doc.nextSibling(second, doc.root()));
}

void testRawViews()
{
    JsonDoc doc;
    const std::string_view text = R"({"k":"va\"l","o":{"x":1}})";
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk), static_cast<int>(parse(text, doc)));
    assertStr(R"(va\"l)", doc.raw(doc.find("k")));
    assertStr(R"({"x":1})", doc.raw(doc.find("o")));
    TEST_ASSERT_EQUAL(text.size(), doc.raw(doc.root()).size());
    TEST_ASSERT_EQUAL(0, static_cast<int>(doc.raw(99).size()));
    TEST_ASSERT_EQUAL(0, static_cast<int>(doc.raw(-5).size()));
}

// ---------------------------------------------------------------- UTF-8

void testUtf8Valid()
{
    assertOk("\"\xC2\xA2\"");                        // U+00A2
    assertOk("\"\xE2\x82\xAC\"");                    // U+20AC
    assertOk("\"\xF0\x9F\x98\x80\"");                // U+1F600
    assertOk("\"\xF4\x8F\xBF\xBF\"");                // U+10FFFF
    assertOk("\"\xED\x9F\xBF\"");                    // U+D7FF
    assertOk("\"\xEE\x80\x80\"");                    // U+E000
    assertOk("{\"\xE4\xB8\xAD\":\"\xE6\x96\x87\"}"); // 中文键值
    TEST_ASSERT_TRUE(web::isValidUtf8("plain ascii"));
    TEST_ASSERT_TRUE(web::isValidUtf8(""));
    TEST_ASSERT_TRUE(web::isValidUtf8("\xE4\xB8\xAD"));
}

void testUtf8Invalid()
{
    const std::array<std::string_view, 12> bad{{
        "\x80",             // 孤立续字节
        "\xC0\x80",         // 过长编码
        "\xC1\xBF",         // 过长编码
        "\xE0\x80\x80",     // 过长三字节
        "\xF0\x80\x80\x80", // 过长四字节
        "\xED\xA0\x80",     // U+D800 代理项
        "\xED\xBF\xBF",     // U+DFFF 代理项
        "\xF4\x90\x80\x80", // > U+10FFFF
        "\xF5\x80\x80\x80", // 非法首字节
        "\xFF",             // 非法字节
        "\xE2\x82",         // 截断三字节
        "\xF0\x9F\x98",     // 截断四字节
    }};
    for (const std::string_view fragment : bad) {
        std::string json = "\"";
        json.append(fragment);
        json.push_back('"');
        assertStatus(json, JsonParseStatus::kInvalidUtf8);
        TEST_ASSERT_FALSE(web::isValidUtf8(fragment));
    }
    // 字符串之外的字节是语法错误而不是 UTF-8 错误。
    assertSyntax("\xC2\xA2");
    // 非法 UTF-8 出现在成员名中。
    assertStatus("{\"\xC0\x80\":1}", JsonParseStatus::kInvalidUtf8);
    // 截断在闭合引号之前。
    assertStatus(std::string_view("\"\xE2\x82", 3), JsonParseStatus::kInvalidUtf8);
}

void testBomRejected()
{
    assertSyntax("\xEF\xBB\xBF{}");
    assertSyntax("\xEF\xBB\xBF[]");
}

void testControlCharactersRejected()
{
    assertSyntax(std::string_view("\"a\nb\"", 5));
    assertSyntax(std::string_view("\"a\tb\"", 5));
    assertSyntax(std::string_view("\"a\x01"
                                  "b\"",
                                  5));
    assertSyntax(std::string_view("\"a\0b\"", 5));
    assertSyntax(std::string_view("\"a\x1F"
                                  "b\"",
                                  5));
    assertOk("\"a\x7F"
             "b\""); // DEL 允许
}

// ---------------------------------------------------------------- 转义

void testEscapeSet()
{
    JsonDoc doc;
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk),
                      static_cast<int>(parse(R"("\"\\\/\b\f\n\r\t")", doc)));
    std::array<char, 16> scratch{};
    std::string_view out;
    TEST_ASSERT_TRUE(doc.decodeString(doc.root(), scratch, out));
    assertStr("\"\\/\b\f\n\r\t", out);
}

void testEscapeInvalid()
{
    assertSyntax(R"("\x")");
    assertSyntax(R"("\a")");
    assertSyntax(R"("\U0041")");
    assertSyntax(R"("\u12")");
    assertSyntax(R"("\u12G4")");
    assertSyntax(R"("\)");
    assertSyntax(R"("abc\)");
    assertSyntax(R"("\u")");
}

void testUnicodeEscapeDecoding()
{
    JsonDoc doc;
    std::array<char, 32> scratch{};
    std::string_view out;
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk),
                      static_cast<int>(parse(R"("\u0041\u00a2\u20AC\ud83d\ude00")", doc)));
    TEST_ASSERT_TRUE(doc.decodeString(doc.root(), scratch, out));
    assertStr("A\xC2\xA2\xE2\x82\xAC\xF0\x9F\x98\x80", out);
    // \u0000 解码为 NUL 字节。
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk),
                      static_cast<int>(parse(R"("a\u0000b")", doc)));
    TEST_ASSERT_TRUE(doc.decodeString(doc.root(), scratch, out));
    TEST_ASSERT_EQUAL(3, static_cast<int>(out.size()));
    TEST_ASSERT_EQUAL('\0', out[1]);
}

void testSurrogates()
{
    assertOk(R"("\ud800\udc00")");
    assertOk(R"("\udbff\udfff")");
    assertSyntax(R"("\ud800")");       // 孤立高代理项
    assertSyntax(R"("\udc00")");       // 孤立低代理项
    assertSyntax(R"("\ud800\u0041")"); // 高代理项后不是低代理项
    assertSyntax(R"("\ud800x")");      // 高代理项后无转义
    assertSyntax(R"("\udc00\ud800")"); // 顺序颠倒
    assertSyntax(R"("\ud800\ud800")"); // 两个高代理项
}

void testUnicodeEscapeDisabled()
{
    JsonDoc doc;
    JsonOptions options;
    options.allowUnicodeEscape = false;
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kSyntaxError),
                      static_cast<int>(parseWith(R"({"a":"\u0041"})", doc, options)));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kSyntaxError),
                      static_cast<int>(parseWith(R"({"\u0061":1})", doc, options)));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk),
                      static_cast<int>(parseWith(R"({"a":"\n\t"})", doc, options)));
}

void testDecodeStringZeroCopyAndScratch()
{
    JsonDoc doc;
    const std::string_view text = R"({"plain":"hello","esc":"a\nb"})";
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk), static_cast<int>(parse(text, doc)));
    std::array<char, 8> scratch{};
    std::string_view out;
    // 无转义：零拷贝，视图指向原文，scratch 可为空。
    TEST_ASSERT_TRUE(doc.decodeString(doc.find("plain"), std::span<char>{}, out));
    assertStr("hello", out);
    TEST_ASSERT_TRUE(out.data() >= text.data() && out.data() < text.data() + text.size());
    // 有转义：写入 scratch。
    TEST_ASSERT_TRUE(doc.decodeString(doc.find("esc"), scratch, out));
    assertStr("a\nb", out);
    TEST_ASSERT_TRUE(out.data() == scratch.data());
    // 非字符串。
    JsonDoc numbers;
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk),
                      static_cast<int>(parse("[1]", numbers)));
    TEST_ASSERT_FALSE(numbers.decodeString(1, scratch, out));
    TEST_ASSERT_FALSE(doc.decodeString(-1, scratch, out));
    TEST_ASSERT_FALSE(doc.decodeString(500, scratch, out));
}

void testDecodeBufferTooSmall()
{
    JsonDoc doc;
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk),
                      static_cast<int>(parse(R"({"s":"ab\ncd"})", doc)));
    std::string_view out = "keep";
    std::array<char, 4> tooSmall{};
    TEST_ASSERT_FALSE(doc.getString("s", tooSmall, out));
    assertStr("keep", out); // 失败不修改输出
    std::array<char, 5> exact{};
    TEST_ASSERT_TRUE(doc.getString("s", exact, out));
    assertStr("ab\ncd", out);
    TEST_ASSERT_FALSE(doc.getString("s", std::span<char>{}, out));
    // 空字符串解码成功。
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk),
                      static_cast<int>(parse(R"({"s":""})", doc)));
    TEST_ASSERT_TRUE(doc.getString("s", std::span<char>{}, out));
    TEST_ASSERT_EQUAL(0, static_cast<int>(out.size()));
}

void testEqualsStringEscapeEquivalent()
{
    JsonDoc doc;
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk),
                      static_cast<int>(parse(R"({"op":"dev\u002ecaps","x":"dev.status"})", doc)));
    TEST_ASSERT_TRUE(doc.equalsString(doc.find("op"), "dev.caps"));
    TEST_ASSERT_FALSE(doc.equalsString(doc.find("op"), "dev.status"));
    TEST_ASSERT_TRUE(doc.equalsString(doc.find("x"), "dev.status"));
    TEST_ASSERT_FALSE(doc.equalsString(doc.find("x"), "dev.statu"));
    TEST_ASSERT_FALSE(doc.equalsString(doc.find("x"), "dev.status2"));
    TEST_ASSERT_FALSE(doc.equalsString(doc.root(), "dev.status"));
}

// ---------------------------------------------------------------- 重复键

void testDuplicateKeys()
{
    assertStatus(R"({"a":1,"a":2})", JsonParseStatus::kDuplicateKey);
    assertStatus(R"({"a":{"b":1,"b":2}})", JsonParseStatus::kDuplicateKey);
    assertStatus(R"({"a":[{"x":1,"x":1}]})", JsonParseStatus::kDuplicateKey);
    assertStatus(R"({"id":1,"op":"x","id":2})", JsonParseStatus::kDuplicateKey);
    assertStatus(R"({"id":1,"\u0069d":2})", JsonParseStatus::kDuplicateKey);
    assertStatus(R"({"\u0069d":1,"id":2})", JsonParseStatus::kDuplicateKey);
    assertStatus(R"({"a":{"\u0062":1,"b":2}})", JsonParseStatus::kDuplicateKey);
    assertStatus(R"({"\u0069\u0064":1,"i\u0064":2})", JsonParseStatus::kDuplicateKey);
    assertStatus(R"({"a\nb":1,"a\u000ab":2})", JsonParseStatus::kDuplicateKey);
    // 不同对象中的同名键、数组内同名对象均合法。
    assertOk(R"({"a":{"b":1},"c":{"b":2},"d":[{"b":1},{"b":2}]})");
    // 相近但不同的键。
    assertOk(R"({"a":1,"A":2,"a ":3,"":4})");
}

void testDuplicateKeysAllowedWhenDisabled()
{
    JsonDoc doc;
    JsonOptions options;
    options.rejectDuplicateKeys = false;
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk),
                      static_cast<int>(parseWith(R"({"a":1,"a":2})", doc, options)));
    // findChild 返回第一个匹配。
    uint32_t value = 0;
    TEST_ASSERT_TRUE(doc.getUInt32("a", value));
    TEST_ASSERT_EQUAL_UINT32(1, value);
}

// ---------------------------------------------------------------- 路径与查找

void testPathLookup()
{
    JsonDoc doc;
    const std::string_view text =
        R"({"v":1,"id":9,"op":"fence.put","args":{"slot":3,"nested":{"deep":true},"name":"a"}})";
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk), static_cast<int>(parse(text, doc)));
    uint32_t value = 0;
    TEST_ASSERT_TRUE(doc.getUInt32("args.slot", value));
    TEST_ASSERT_EQUAL_UINT32(3, value);
    bool flag = false;
    TEST_ASSERT_TRUE(doc.getBool("args.nested.deep", flag));
    TEST_ASSERT_TRUE(flag);
    TEST_ASSERT_TRUE(doc.find("args.nested.deep.more") < 0);
    TEST_ASSERT_TRUE(doc.find("args.missing") < 0);
    TEST_ASSERT_TRUE(doc.find("missing.slot") < 0);
    TEST_ASSERT_TRUE(doc.find("args..slot") < 0);
    TEST_ASSERT_TRUE(doc.find(".args") < 0);
    TEST_ASSERT_TRUE(doc.find("args.") < 0);
    TEST_ASSERT_EQUAL(doc.root(), doc.find(""));
    TEST_ASSERT_TRUE(doc.find("op.x") < 0); // 在字符串上继续下钻
    // findChild 只在直接子项里找。
    TEST_ASSERT_TRUE(doc.findChild(doc.root(), "slot") < 0);
    TEST_ASSERT_TRUE(doc.findChild(doc.find("args"), "slot") >= 0);
    TEST_ASSERT_TRUE(doc.findChild(doc.find("op"), "slot") < 0);
    TEST_ASSERT_TRUE(doc.findChild(-1, "x") < 0);
    // 键含转义时按解码后比较。
    JsonDoc escaped;
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk),
                      static_cast<int>(parse(R"({"s\u006Cot":4})", escaped)));
    TEST_ASSERT_TRUE(escaped.getUInt32("slot", value));
    TEST_ASSERT_EQUAL_UINT32(4, value);
    // 数组上不能按键查找。
    JsonDoc array;
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk),
                      static_cast<int>(parse(R"({"a":[1,2]})", array)));
    TEST_ASSERT_TRUE(array.find("a.0") < 0);
}

// ---------------------------------------------------------------- 严格整数

void testUInt32Bounds()
{
    JsonDoc doc;
    uint32_t value = 99;
    const auto read = [&](std::string_view json, uint32_t &out) {
        TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk),
                          static_cast<int>(parse(json, doc)));
        return doc.readUInt32(doc.find("n"), out);
    };
    TEST_ASSERT_TRUE(read(R"({"n":0})", value));
    TEST_ASSERT_EQUAL_UINT32(0, value);
    TEST_ASSERT_TRUE(read(R"({"n":4294967295})", value));
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, value);
    value = 7;
    TEST_ASSERT_FALSE(read(R"({"n":4294967296})", value));
    TEST_ASSERT_FALSE(read(R"({"n":99999999999999999999})", value));
    TEST_ASSERT_FALSE(read(R"({"n":-1})", value));
    TEST_ASSERT_FALSE(read(R"({"n":-0})", value));
    TEST_ASSERT_FALSE(read(R"({"n":1.5})", value));
    TEST_ASSERT_FALSE(read(R"({"n":1.0})", value));
    TEST_ASSERT_FALSE(read(R"({"n":1e3})", value));
    TEST_ASSERT_FALSE(read(R"({"n":1E3})", value));
    TEST_ASSERT_FALSE(read(R"({"n":"5"})", value));
    TEST_ASSERT_FALSE(read(R"({"n":true})", value));
    TEST_ASSERT_FALSE(read(R"({"n":null})", value));
    TEST_ASSERT_FALSE(read(R"({"n":[1]})", value));
    TEST_ASSERT_EQUAL_UINT32(7, value); // 失败不改输出
    assertSyntax(R"({"n":01})");        // 前导零在词法层拒绝
    assertSyntax(R"({"n":00})");
    // 范围参数。
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk),
                      static_cast<int>(parse(R"({"n":5})", doc)));
    TEST_ASSERT_TRUE(doc.readUInt32(doc.find("n"), value, 5, 5));
    TEST_ASSERT_FALSE(doc.readUInt32(doc.find("n"), value, 6, 10));
    TEST_ASSERT_FALSE(doc.readUInt32(doc.find("n"), value, 0, 4));
    TEST_ASSERT_FALSE(doc.readUInt32(web::kJsonNoToken, value));
}

void testInt32Bounds()
{
    JsonDoc doc;
    int32_t value = 99;
    const auto read = [&](std::string_view json, int32_t &out) {
        TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk),
                          static_cast<int>(parse(json, doc)));
        return doc.readInt32(doc.find("n"), out);
    };
    TEST_ASSERT_TRUE(read(R"({"n":0})", value));
    TEST_ASSERT_EQUAL_INT32(0, value);
    TEST_ASSERT_TRUE(read(R"({"n":-0})", value));
    TEST_ASSERT_EQUAL_INT32(0, value);
    TEST_ASSERT_TRUE(read(R"({"n":2147483647})", value));
    TEST_ASSERT_EQUAL_INT32(INT32_MAX, value);
    TEST_ASSERT_TRUE(read(R"({"n":-2147483648})", value));
    TEST_ASSERT_EQUAL_INT32(INT32_MIN, value);
    value = 7;
    TEST_ASSERT_FALSE(read(R"({"n":2147483648})", value));
    TEST_ASSERT_FALSE(read(R"({"n":-2147483649})", value));
    TEST_ASSERT_FALSE(read(R"({"n":99999999999999999999})", value));
    TEST_ASSERT_FALSE(read(R"({"n":-99999999999999999999})", value));
    TEST_ASSERT_FALSE(read(R"({"n":1.5})", value));
    TEST_ASSERT_FALSE(read(R"({"n":-1.5})", value));
    TEST_ASSERT_FALSE(read(R"({"n":1e2})", value));
    TEST_ASSERT_FALSE(read(R"({"n":"-5"})", value));
    TEST_ASSERT_EQUAL_INT32(7, value);
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk),
                      static_cast<int>(parse(R"({"n":-5})", doc)));
    TEST_ASSERT_TRUE(doc.readInt32(doc.find("n"), value, -5, 5));
    TEST_ASSERT_FALSE(doc.readInt32(doc.find("n"), value, -4, 5));
    TEST_ASSERT_FALSE(doc.readInt32(doc.find("n"), value, -10, -6));
}

void testUInt64Bounds()
{
    constexpr uint64_t kMaxSafe = 9007199254740991ULL; // 2^53 - 1
    JsonDoc doc;
    uint64_t value = 99;
    const auto read = [&](std::string_view json, uint64_t &out) {
        TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk),
                          static_cast<int>(parse(json, doc)));
        return doc.readUInt64(doc.find("n"), out, 0, kMaxSafe);
    };
    TEST_ASSERT_TRUE(read(R"({"n":0})", value));
    TEST_ASSERT_TRUE(read(R"({"n":9007199254740991})", value));
    TEST_ASSERT_TRUE(value == kMaxSafe);
    value = 7;
    TEST_ASSERT_FALSE(read(R"({"n":9007199254740992})", value));
    TEST_ASSERT_FALSE(read(R"({"n":18446744073709551616})", value));
    TEST_ASSERT_FALSE(read(R"({"n":-1})", value));
    TEST_ASSERT_FALSE(read(R"({"n":1.0})", value));
    TEST_ASSERT_FALSE(read(R"({"n":1e3})", value));
    TEST_ASSERT_FALSE(read(R"({"n":"1"})", value));
    TEST_ASSERT_TRUE(value == 7);
    // 默认上限覆盖完整 uint64。
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk),
                      static_cast<int>(parse(R"({"n":18446744073709551615})", doc)));
    TEST_ASSERT_TRUE(doc.getUInt64("n", value));
    TEST_ASSERT_TRUE(value == UINT64_MAX);
}

// ---------------------------------------------------------------- 深度与 token 溢出

std::string nested(size_t levels)
{
    std::string text;
    for (size_t i = 0; i < levels; ++i) {
        text += "[";
    }
    text += "1";
    for (size_t i = 0; i < levels; ++i) {
        text += "]";
    }
    return text;
}

void testDepthLimit()
{
    JsonDoc doc;
    JsonOptions options;
    options.maxDepth = 8;
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk),
                      static_cast<int>(parseWith(nested(8), doc, options)));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kDepthExceeded),
                      static_cast<int>(parseWith(nested(9), doc, options)));
    options.maxDepth = 1;
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk),
                      static_cast<int>(parseWith("[1]", doc, options)));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kDepthExceeded),
                      static_cast<int>(parseWith("[[1]]", doc, options)));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kDepthExceeded),
                      static_cast<int>(parseWith(R"({"a":{}})", doc, options)));
    // 上限被钳制到 kMaxJsonDepth，超大值也不会越界。
    options.maxDepth = 255;
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk),
                      static_cast<int>(parseWith(nested(web::kMaxJsonDepth), doc, options)));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kDepthExceeded),
                      static_cast<int>(parseWith(nested(web::kMaxJsonDepth + 1U), doc, options)));
    // 深层恶意输入不会递归，也不会崩溃。
    const std::string deep = nested(30000);
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kDepthExceeded),
                      static_cast<int>(parseWith(deep, doc, options)));
}

void testTokenOverflow()
{
    JsonDoc doc;
    std::array<JsonToken, 4> small{};
    const std::span<JsonToken> tokens(small);
    // 根 + 3 个标量刚好 4 个 token。
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk),
                      static_cast<int>(web::parseJson("[1,2,3]", tokens, JsonOptions{}, doc)));
    TEST_ASSERT_EQUAL(4, static_cast<int>(doc.tokenCount()));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kTokenOverflow),
                      static_cast<int>(web::parseJson("[1,2,3,4]", tokens, JsonOptions{}, doc)));
    TEST_ASSERT_EQUAL(0, static_cast<int>(doc.tokenCount()));
    TEST_ASSERT_EQUAL(web::kJsonNoToken, doc.root());
    // 零容量数组。
    TEST_ASSERT_EQUAL(
        static_cast<int>(JsonParseStatus::kTokenOverflow),
        static_cast<int>(web::parseJson("1", std::span<JsonToken>{}, JsonOptions{}, doc)));
}

void testInputSizeLimit()
{
    JsonDoc doc;
    std::string big = "\"";
    big.append(web::kMaxJsonInputBytes - 2U, 'a');
    big.push_back('"');
    TEST_ASSERT_EQUAL_UINT32(web::kMaxJsonInputBytes, big.size());
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk), static_cast<int>(parse(big, doc)));
    assertStr(std::string(web::kMaxJsonInputBytes - 2U, 'a'), doc.raw(doc.root()));
    big.insert(1, "a");
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kSyntaxError),
                      static_cast<int>(parse(big, doc)));
}

void testFailureLeavesDocEmpty()
{
    JsonDoc doc;
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk), static_cast<int>(parse("[1]", doc)));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kSyntaxError),
                      static_cast<int>(parse("[1,", doc)));
    TEST_ASSERT_EQUAL(web::kJsonNoToken, doc.root());
    uint32_t value = 0;
    TEST_ASSERT_FALSE(doc.getUInt32("x", value));
}

// ---------------------------------------------------------------- S0 报文

void testS0FencePut()
{
    JsonDoc doc;
    const std::string_view text =
        R"({"v":1,"id":101,"op":"fence.put","args":{"fence_id":7,"crc":4294967295,)"
        R"("kind":"polygon","vertices":[[1200000,-300000],[1200010,-300000],[1200010,-300010]]}})";
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk), static_cast<int>(parse(text, doc)));
    uint32_t u = 0;
    int32_t i = 0;
    TEST_ASSERT_TRUE(doc.getUInt32("id", u));
    TEST_ASSERT_EQUAL_UINT32(101, u);
    TEST_ASSERT_TRUE(doc.getUInt32("args.crc", u));
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, u);
    TEST_ASSERT_TRUE(doc.equalsString(doc.find("op"), "fence.put"));
    const int32_t vertices = doc.find("args.vertices");
    TEST_ASSERT_TRUE(doc.isArray(vertices));
    TEST_ASSERT_EQUAL(3, static_cast<int>(doc.childCount(vertices)));
    int32_t vertex = doc.firstChild(vertices);
    const std::array<int32_t, 3> lon{1200000, 1200010, 1200010};
    const std::array<int32_t, 3> lat{-300000, -300000, -300010};
    for (size_t n = 0; n < 3; ++n) {
        TEST_ASSERT_TRUE(doc.isArray(vertex));
        const int32_t x = doc.firstChild(vertex);
        const int32_t y = doc.nextSibling(x, vertex);
        TEST_ASSERT_TRUE(doc.readInt32(x, i));
        TEST_ASSERT_EQUAL_INT32(lon[n], i);
        TEST_ASSERT_TRUE(doc.readInt32(y, i));
        TEST_ASSERT_EQUAL_INT32(lat[n], i);
        TEST_ASSERT_EQUAL(web::kJsonNoToken, doc.nextSibling(y, vertex));
        vertex = doc.nextSibling(vertex, vertices);
    }
    TEST_ASSERT_EQUAL(web::kJsonNoToken, vertex);
}

void testS0FencePatchSyncAlarm()
{
    JsonDoc doc;
    uint64_t utc = 0;
    uint32_t u = 0;
    bool flag = false;
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk),
                      static_cast<int>(parse(
                          R"({"v":1,"id":2,"op":"fence.patch","args":{"fence_id":1,)"
                          R"("enabled":true,"valid_from_ms":1700000000000,"patch":{"radius":50}}})",
                          doc)));
    TEST_ASSERT_TRUE(doc.getBool("args.enabled", flag));
    TEST_ASSERT_TRUE(doc.getUInt64("args.valid_from_ms", utc, 0, 9007199254740991ULL));
    TEST_ASSERT_TRUE(utc == 1700000000000ULL);
    TEST_ASSERT_TRUE(doc.getUInt32("args.patch.radius", u));
    TEST_ASSERT_EQUAL_UINT32(50, u);
    TEST_ASSERT_EQUAL(
        static_cast<int>(JsonParseStatus::kOk),
        static_cast<int>(parse(R"({"v":1,"id":3,"op":"fence.sync.begin","args":{"count":2,)"
                               R"("ids":[3,4],"utc_ms":9007199254740991}})",
                               doc)));
    TEST_ASSERT_TRUE(doc.getUInt64("args.utc_ms", utc, 0, 9007199254740991ULL));
    TEST_ASSERT_TRUE(utc == 9007199254740991ULL);
    TEST_ASSERT_EQUAL(2, static_cast<int>(doc.childCount(doc.find("args.ids"))));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk),
                      static_cast<int>(parse(
                          R"({"v":1,"id":4,"op":"alarm.profile.set","args":{"profile":)"
                          R"({"warn":[10,20,30],"alarm":{"hold":5,"levels":[{"d":1},{"d":2}]}}}})",
                          doc)));
    TEST_ASSERT_TRUE(doc.isArray(doc.find("args.profile.warn")));
    TEST_ASSERT_EQUAL(2, static_cast<int>(doc.childCount(doc.find("args.profile.alarm.levels"))));
    TEST_ASSERT_TRUE(doc.getUInt32("args.profile.alarm.hold", u));
    TEST_ASSERT_EQUAL_UINT32(5, u);
    // utc_ms 越界（2^53）被拒绝，但报文本身合法。
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk),
                      static_cast<int>(parse(R"({"args":{"utc_ms":9007199254740992}})", doc)));
    TEST_ASSERT_FALSE(doc.getUInt64("args.utc_ms", utc, 0, 9007199254740991ULL));
}

void testS0EnvelopeFullSize()
{
    // 200 B 下行内的完整 envelope，用 32 个 token 的预算必须可解析。
    std::array<JsonToken, 32> tokens{};
    JsonDoc doc;
    const std::string_view text =
        R"({"v":1,"id":4294967295,"op":"fence.sync.begin","args":{"count":3,"ids":[1,2,3],"utc_ms":1700000000000}})";
    TEST_ASSERT_TRUE(text.size() <= 200);
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk),
                      static_cast<int>(web::parseJson(text, tokens, JsonOptions{}, doc)));
}

// ---------------------------------------------------------------- 容错 id 预提取

JsonIdScan scanId(std::string_view text, uint32_t &id)
{
    return web::scanTopLevelId(text, 6, id);
}

void testScanIdValid()
{
    uint32_t id = 0;
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kFound),
                      static_cast<int>(scanId(R"({"v":1,"id":42,"op":"x","args":{}})", id)));
    TEST_ASSERT_EQUAL_UINT32(42, id);
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kFound),
                      static_cast<int>(scanId(R"({"id":4294967295})", id)));
    TEST_ASSERT_EQUAL_UINT32(UINT32_MAX, id);
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kFound),
                      static_cast<int>(scanId(R"({"id":0})", id)));
    TEST_ASSERT_EQUAL_UINT32(0, id);
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kFound),
                      static_cast<int>(scanId(R"( { "id" : 7 , "v" : 1 } )", id)));
    TEST_ASSERT_EQUAL_UINT32(7, id);
    // 转义等价的 "id" 也是 id。
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kFound),
                      static_cast<int>(scanId(R"({"\u0069d":9})", id)));
    TEST_ASSERT_EQUAL_UINT32(9, id);
}

void testScanIdAfterCorruption()
{
    uint32_t id = 0;
    // id 在损坏点之前：仍可提取。
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kFound),
                      static_cast<int>(scanId(R"({"id":5,"op":)", id)));
    TEST_ASSERT_EQUAL_UINT32(5, id);
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kFound),
                      static_cast<int>(scanId(R"({"id":6,"op":"bad\xff"})", id)));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kFound),
                      static_cast<int>(scanId(R"({"id":8,"v":1,"args":{"a":1,"a":2}})", id)));
    TEST_ASSERT_EQUAL_UINT32(8, id);
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kFound),
                      static_cast<int>(scanId(R"({"id":10,"x":01})", id)));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kFound),
                      static_cast<int>(scanId("{\"id\":11,\"x\":\"a\nb\"}", id)));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kFound),
                      static_cast<int>(scanId(R"({"id":12,"op":"\ud800"})", id)));
    TEST_ASSERT_EQUAL_UINT32(12, id);
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kFound),
                      static_cast<int>(scanId(R"({"id":13,"a":[1,2,)", id)));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kFound),
                      static_cast<int>(scanId(R"({"id":14})garbage)", id)));
    TEST_ASSERT_EQUAL_UINT32(14, id);
}

void testScanIdAbsentOrCorruptedBefore()
{
    uint32_t id = 123;
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kAbsent),
                      static_cast<int>(scanId(R"({"op":)", id)));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kAbsent), static_cast<int>(scanId("", id)));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kAbsent), static_cast<int>(scanId("[]", id)));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kAbsent), static_cast<int>(scanId("{}", id)));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kAbsent),
                      static_cast<int>(scanId(R"({"v":1,"op":"x"})", id)));
    // 损坏发生在 id 之前，后面的 id 不可信。
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kAbsent),
                      static_cast<int>(scanId(R"({"v":x,"id":5})", id)));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kAbsent),
                      static_cast<int>(scanId(R"({"op":"a\xff","id":5})", id)));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kAbsent),
                      static_cast<int>(scanId(R"({"id")", id)));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kAbsent),
                      static_cast<int>(scanId(R"({"id":)", id)));
    TEST_ASSERT_EQUAL_UINT32(123, id); // 非 kFound 不改输出
}

void testScanIdNestedNotMistaken()
{
    uint32_t id = 0;
    // 嵌套对象里的 "id" 不是顶层 id。
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kAbsent),
                      static_cast<int>(scanId(R"({"args":{"id":8}})", id)));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kAbsent),
                      static_cast<int>(scanId(R"({"args":{"id":8})", id)));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kAbsent),
                      static_cast<int>(scanId(R"({"a":[{"id":1}],"b":"id"})", id)));
    // 字符串值里的 "id": 文本不是成员。
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kAbsent),
                      static_cast<int>(scanId(R"({"op":"\"id\":5"})", id)));
    // 顶层 id 与嵌套 id 并存时取顶层。
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kFound),
                      static_cast<int>(scanId(R"({"args":{"id":8},"id":9})", id)));
    TEST_ASSERT_EQUAL_UINT32(9, id);
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kFound),
                      static_cast<int>(scanId(R"({"id":9,"args":{"id":8}})", id)));
    TEST_ASSERT_EQUAL_UINT32(9, id);
}

void testScanIdDuplicate()
{
    uint32_t id = 0;
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kDuplicate),
                      static_cast<int>(scanId(R"({"id":4,"id":5})", id)));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kDuplicate),
                      static_cast<int>(scanId(R"({"id":4,"v":1,"id":4})", id)));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kDuplicate),
                      static_cast<int>(scanId(R"({"id":4,"\u0069d":4})", id)));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kDuplicate),
                      static_cast<int>(scanId(R"({"id":4,"id":)", id)));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kDuplicate),
                      static_cast<int>(scanId(R"({"id":4,"id":"x"})", id)));
}

void testScanIdInvalidValue()
{
    uint32_t id = 0;
    const std::array<std::string_view, 10> bad{{
        R"({"id":-1})",
        R"({"id":-0})",
        R"({"id":1.5})",
        R"({"id":1e3})",
        R"({"id":"5"})",
        R"({"id":4294967296})",
        R"({"id":99999999999999999999})",
        R"({"id":true})",
        R"({"id":null})",
        R"({"id":[1]})",
    }};
    for (const std::string_view text : bad) {
        const JsonIdScan result = scanId(text, id);
        TEST_ASSERT_TRUE(result == JsonIdScan::kInvalid);
    }
    // 词法非法的数字（前导零）属于损坏点，id 视为不存在（同样被丢弃）。
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kAbsent),
                      static_cast<int>(scanId(R"({"id":00})", id)));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kAbsent),
                      static_cast<int>(scanId(R"({"id":01})", id)));
    // 数字后紧跟垃圾，不能取数字前缀。
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kAbsent),
                      static_cast<int>(scanId(R"({"id":5x})", id)));
}

void testScanIdDepthBudget()
{
    uint32_t id = 0;
    // maxDepth=2：顶层对象是第 1 层，值里只允许再开 1 层。
    TEST_ASSERT_EQUAL(static_cast<int>(JsonIdScan::kFound),
                      static_cast<int>(web::scanTopLevelId(R"({"id":1,"a":{"b":1}})", 2, id)));
    // 值里的容器超过预算视为损坏点；id 在其前仍可提取。
    TEST_ASSERT_EQUAL(
        static_cast<int>(JsonIdScan::kFound),
        static_cast<int>(web::scanTopLevelId(R"({"id":2,"a":{"b":{"c":1}}})", 2, id)));
    TEST_ASSERT_EQUAL_UINT32(2, id);
    TEST_ASSERT_EQUAL(
        static_cast<int>(JsonIdScan::kAbsent),
        static_cast<int>(web::scanTopLevelId(R"({"a":{"b":{"c":1}},"id":3})", 2, id)));
}

// ---------------------------------------------------------------- 扁平对象流式扫描

struct Collected {
    std::array<std::string, 8> keys{};
    std::array<std::string, 8> values{};
    std::array<JsonType, 8> types{};
    size_t count = 0;
    size_t abortAt = 99;
};

bool collect(void *context, const web::JsonMember &member) noexcept
{
    auto *state = static_cast<Collected *>(context);
    if (state->count >= state->keys.size()) {
        return false;
    }
    state->keys[state->count] = std::string(member.key);
    state->values[state->count] = std::string(member.value);
    state->types[state->count] = member.type;
    ++state->count;
    return state->count != state->abortAt;
}

JsonParseStatus scan(std::string_view text, Collected &state, const JsonOptions &options = {})
{
    std::array<uint16_t, 8> scratch{};
    return web::scanFlatObject(text, options, scratch, collect, &state);
}

void testScanFlatObject()
{
    Collected state;
    TEST_ASSERT_EQUAL(
        static_cast<int>(JsonParseStatus::kOk),
        static_cast<int>(scan(R"( {"t":"set","id":7,"on":true,"z":null,"e":""} )", state)));
    TEST_ASSERT_EQUAL(5, static_cast<int>(state.count));
    TEST_ASSERT_EQUAL_STRING("t", state.keys[0].c_str());
    TEST_ASSERT_EQUAL_STRING("set", state.values[0].c_str());
    TEST_ASSERT_EQUAL(static_cast<int>(JsonType::kString), static_cast<int>(state.types[0]));
    TEST_ASSERT_EQUAL_STRING("7", state.values[1].c_str());
    TEST_ASSERT_EQUAL(static_cast<int>(JsonType::kNumber), static_cast<int>(state.types[1]));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonType::kBool), static_cast<int>(state.types[2]));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonType::kNull), static_cast<int>(state.types[3]));
    TEST_ASSERT_EQUAL_STRING("", state.values[4].c_str());
    Collected empty;
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk), static_cast<int>(scan("{}", empty)));
    TEST_ASSERT_EQUAL(0, static_cast<int>(empty.count));
}

void testScanFlatObjectRejects()
{
    Collected state;
    const auto status = [&](std::string_view text) {
        state = Collected{};
        return static_cast<int>(scan(text, state));
    };
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kSyntaxError), status(R"({"a":{}})"));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kSyntaxError), status(R"({"a":[1]})"));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kSyntaxError), status("[]"));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kSyntaxError), status(R"({"a":1,})"));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kSyntaxError), status(R"({"a":1}x)"));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kSyntaxError), status(R"({"a":01})"));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kSyntaxError), status(R"({"a":1x})"));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kSyntaxError), status(R"({"a":truex})"));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kSyntaxError), status(R"({"a":1)"));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kDuplicateKey), status(R"({"a":1,"a":2})"));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kDuplicateKey),
                      status(R"({"a":1,"\u0061":2})"));
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kInvalidUtf8),
                      status("{\"a\":\"\xC0\x80\"}"));
}

void testScanFlatObjectOrderAndAbort()
{
    // 回调在词法与重复键校验之后按出现顺序触发；后面的损坏不会抹掉已回调的成员。
    Collected state;
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kSyntaxError),
                      static_cast<int>(scan(R"({"a":1,"b":2,"c":)", state)));
    TEST_ASSERT_EQUAL(2, static_cast<int>(state.count));
    // 回调返回 false 立刻中止。
    Collected abortAfterTwo;
    abortAfterTwo.abortAt = 2;
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kAborted),
                      static_cast<int>(scan(R"({"a":1,"b":2,"c":3,"d":x})", abortAfterTwo)));
    TEST_ASSERT_EQUAL(2, static_cast<int>(abortAfterTwo.count));
    // 转义键以未展开形式回调。
    Collected escaped;
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk),
                      static_cast<int>(scan(R"({"k\u0065y":"v\n"})", escaped)));
    TEST_ASSERT_EQUAL_STRING(R"(k\u0065y)", escaped.keys[0].c_str());
    TEST_ASSERT_EQUAL_STRING(R"(v\n)", escaped.values[0].c_str());
    // \u 被禁用时直接语法错误。
    JsonOptions options;
    options.allowUnicodeEscape = false;
    Collected disabled;
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kSyntaxError),
                      static_cast<int>(scan(R"({"a":"\u0041"})", disabled, options)));
}

void testScanFlatObjectScratchOverflow()
{
    std::array<uint16_t, 2> scratch{};
    Collected state;
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kTokenOverflow),
                      static_cast<int>(web::scanFlatObject(R"({"a":1,"b":2,"c":3})", JsonOptions{},
                                                           scratch, collect, &state)));
    state = Collected{};
    TEST_ASSERT_EQUAL(static_cast<int>(JsonParseStatus::kOk),
                      static_cast<int>(web::scanFlatObject(R"({"a":1,"b":2})", JsonOptions{},
                                                           scratch, collect, &state)));
    TEST_ASSERT_EQUAL(2, static_cast<int>(state.count));
}

void testDecodeJsonStringHelper()
{
    std::array<char, 8> scratch{};
    std::string_view out;
    TEST_ASSERT_TRUE(web::decodeJsonString(R"(a\u0062\n)", scratch, out));
    assertStr("ab\n", out);
    std::array<char, 2> small{};
    TEST_ASSERT_FALSE(web::decodeJsonString(R"(abc\n)", small, out));
}

} // namespace

void setUp() {}
void tearDown() {}

int main()
{
    UNITY_BEGIN();
    RUN_TEST(testTokenSizeAndTypes);
    RUN_TEST(testScalarRoots);
    RUN_TEST(testEmptyAndWhitespaceOnly);
    RUN_TEST(testSyntaxErrors);
    RUN_TEST(testTrailingWhitespaceAllowed);
    RUN_TEST(testNumberGrammar);
    RUN_TEST(testNestedStructure);
    RUN_TEST(testRawViews);
    RUN_TEST(testUtf8Valid);
    RUN_TEST(testUtf8Invalid);
    RUN_TEST(testBomRejected);
    RUN_TEST(testControlCharactersRejected);
    RUN_TEST(testEscapeSet);
    RUN_TEST(testEscapeInvalid);
    RUN_TEST(testUnicodeEscapeDecoding);
    RUN_TEST(testSurrogates);
    RUN_TEST(testUnicodeEscapeDisabled);
    RUN_TEST(testDecodeStringZeroCopyAndScratch);
    RUN_TEST(testDecodeBufferTooSmall);
    RUN_TEST(testEqualsStringEscapeEquivalent);
    RUN_TEST(testDuplicateKeys);
    RUN_TEST(testDuplicateKeysAllowedWhenDisabled);
    RUN_TEST(testPathLookup);
    RUN_TEST(testUInt32Bounds);
    RUN_TEST(testInt32Bounds);
    RUN_TEST(testUInt64Bounds);
    RUN_TEST(testDepthLimit);
    RUN_TEST(testTokenOverflow);
    RUN_TEST(testInputSizeLimit);
    RUN_TEST(testFailureLeavesDocEmpty);
    RUN_TEST(testS0FencePut);
    RUN_TEST(testS0FencePatchSyncAlarm);
    RUN_TEST(testS0EnvelopeFullSize);
    RUN_TEST(testScanIdValid);
    RUN_TEST(testScanIdAfterCorruption);
    RUN_TEST(testScanIdAbsentOrCorruptedBefore);
    RUN_TEST(testScanIdNestedNotMistaken);
    RUN_TEST(testScanIdDuplicate);
    RUN_TEST(testScanIdInvalidValue);
    RUN_TEST(testScanIdDepthBudget);
    RUN_TEST(testScanFlatObject);
    RUN_TEST(testScanFlatObjectRejects);
    RUN_TEST(testScanFlatObjectOrderAndAbort);
    RUN_TEST(testScanFlatObjectScratchOverflow);
    RUN_TEST(testDecodeJsonStringHelper);
    return UNITY_END();
}
