/* 教师 sylib.h 只给出了 extern 声明；补上计时变量定义，才能从源码重建运行库。 */
#include "sylib.h"
struct timeval _sysy_start, _sysy_end;
int _sysy_l1[_SYSY_N], _sysy_l2[_SYSY_N];
int _sysy_h[_SYSY_N], _sysy_m[_SYSY_N], _sysy_s[_SYSY_N], _sysy_us[_SYSY_N];
int _sysy_idx;
