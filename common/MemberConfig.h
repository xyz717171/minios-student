#ifndef MINIOS_MEMBER_CONFIG_H
#define MINIOS_MEMBER_CONFIG_H

// ============================================================================
// [重要] 首次编译或重新拷贝工程后，请先修改以下 3 项为本人真实信息再按 F9 编译！
//   1. MINIOS_STUDENT_ID   : 本人真实学号（不可留空或保留 20240000）
//   2. MINIOS_STUDENT_NAME : 本人真实姓名（不可保留默认占位符）
//   3. MINIOS_MEMBER_ROLE  : 分工角色（A~E），分别对应：
//      A=微内核与硬件探测，B=进程与调度，C=存储与虚存，D=设备与死锁，E=磁盘与空间
// ============================================================================
#define MINIOS_STUDENT_ID    "542413460102"
#define MINIOS_STUDENT_NAME  "陈柯"
#define MINIOS_MEMBER_ROLE   "E"

#if !defined(MINIOS_ALLOW_DEFAULT_CONFIG)
namespace minios_cfg_guard {
constexpr bool StrEq(const char* a, const char* b) {
    return (*a == *b) && (*a == '\0' || StrEq(a + 1, b + 1));
}
constexpr int StrLen(const char* s) {
    return (*s == '\0') ? 0 : (1 + StrLen(s + 1));
}
constexpr bool ValidRole(const char* r) {
    return StrLen(r) == 1 && (r[0] >= 'A' && r[0] <= 'E');
}
static_assert(StrLen(MINIOS_STUDENT_ID) >= 6 &&
              !StrEq(MINIOS_STUDENT_ID, "20240000") &&
              !StrEq(MINIOS_STUDENT_ID, "unknown"),
              "[MiniOS 防呆提示] 请先在 common/MemberConfig.h 中将 MINIOS_STUDENT_ID 修改为本人真实学号！");
static_assert(StrLen(MINIOS_STUDENT_NAME) > 0 &&
              !StrEq(MINIOS_STUDENT_NAME, "请填写本人姓名") &&
              !StrEq(MINIOS_STUDENT_NAME, "张三"),
              "[MiniOS 防呆提示] 请先在 common/MemberConfig.h 中将 MINIOS_STUDENT_NAME 修改为本人真实姓名！");
static_assert(ValidRole(MINIOS_MEMBER_ROLE),
              "[MiniOS 防呆提示] 请先在 common/MemberConfig.h 中将 MINIOS_MEMBER_ROLE 修改为分工角色 A~E 之一！");
} // namespace minios_cfg_guard
#endif

#endif // MINIOS_MEMBER_CONFIG_H
