在 CubeMX 里配好：F103C8、72MHz、PA0–3、PB0–7、TIM2 2ms 中断。
2. Generate Code。
3. 不要用那份“自带全套 MX_*”的整文件替换，而是：
• 只把显示逻辑（kFont、App_Display_*、tick_fsm 等）拷进 Cube 生成的 main.c 的 USER CODE 区；
• 在 Cube 生成的 main() 里只加几行：
Copy code
HAL_TIM_Base_Start_IT(&htim2);
App_Display_Init();
// while(1) 里 App_Display_Task();

