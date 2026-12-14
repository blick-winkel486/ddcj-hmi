import QtQuick 2.15

// 统一面板（语义名）：材质在 components/Panel.qml（微渐变/描边/顶缘高光）。
// 页面里用 Card 表达"一块面板"，不要各自画背景 —— 否则材质又会散到 14 个页面。
// ★ 圆角 6：圆角越大越像 App，越小越像面板。
Panel {}