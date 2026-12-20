#ifndef WEB_UI_H
#define WEB_UI_H

#include <stdint.h>

#define BNG_WEB_PORT 8090

int  web_ui_start(uint16_t port);
void web_ui_stop(void);

#endif
