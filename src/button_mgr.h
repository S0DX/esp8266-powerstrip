#ifndef BUTTON_MGR_H
#define BUTTON_MGR_H

#include <Arduino.h>

class ButtonHandler {
public:
    static void init();
    static void handle();
    // 是否有未处理的中断边沿、去抖进行中或按钮处于按下状态（用于主循环阻止进入长休眠）
    static bool isActive();

    typedef enum {
        CLICK_PRESS,
        CLICK_RELEASE
    } ClickType;

    static void setCallback(void (*callback)(ClickType));

private:
    static void IRAM_ATTR onButtonISR();
    static volatile bool irq_pending_;
    static unsigned long last_release_time_;
    static unsigned long debounce_start_time_;
    static void (*callback_)(ClickType);
    static int button_state_;
};

#endif