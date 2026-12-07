#ifndef FEATURES_VOICE_CHAT_TESTS_CONTRACT_H
#define FEATURES_VOICE_CHAT_TESTS_CONTRACT_H

#include "features/voice_chat/voice_backend.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Cases every voice backend must pass, written against voice_backend.h alone. The environment
   opens a fresh backend per case and lets time pass with sound at its microphone; a real
   platform runs the cases in real time with `speak` sleeping and pumping its SDK. */

typedef struct voice_backend_contract_env {
    void *context;
    voice_backend_t *(*open)(void *context); /* destroyed by the case through ops->destroy */
    void (*speak)(void *context, voice_backend_t *backend, double seconds);
    double settle_s; /* recorded sound is capturable within this long */
    /* A stop's tail is out within this long of speaking stopped; zero: settle_s. */
    double tail_s;
} voice_backend_contract_env_t;

void voice_backend_contract_use(const voice_backend_contract_env_t *env);
void voice_backend_contract_run_all(void);

#ifdef __cplusplus
}
#endif

#endif
