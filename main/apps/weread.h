// 微信读书伴侣：读书应用里「微信读书」标签页的内容（数据来自 Mac 小服务 /v1/weread）。
#pragma once

namespace weread {

void enter();              // 切到这个标签页 / 带着这个标签页进读书时调：数据旧了就同步
void draw();               // 画标签按钮下面的内容
bool touch(int x, int y);  // 处理点击；返回 true 表示要重画
bool loop();               // 每轮调一次；同步结果回来了返回 true（要重画）

}  // namespace weread
