/**
 * @file    seven_seg_display.h
 * @brief   四位七段数码管演示 — 应用层 API（做法1：与 CubeMX 工程配合）
 */
#ifndef SEVEN_SEG_DISPLAY_H
#define SEVEN_SEG_DISPLAY_H

#ifdef __cplusplus
extern "C" {
#endif

void App_Display_Init(void);
void App_Display_Task(void);
void App_Display_ScanTick(void);

#ifdef __cplusplus
}
#endif

#endif /* SEVEN_SEG_DISPLAY_H */
