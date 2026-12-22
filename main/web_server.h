#ifndef THEREMIN_WEB_SERVER_H
#define THEREMIN_WEB_SERVER_H

#include "esp_err.h"
#include "synth.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t web_server_start(theremin_synth_t *synth);

#ifdef __cplusplus
}
#endif

#endif /* THEREMIN_WEB_SERVER_H */
