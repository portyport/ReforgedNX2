#ifndef WC3_TRAIN_REFUND_H
#define WC3_TRAIN_REFUND_H

#include "../g_local.h"

typedef struct {
    player_t *player;
    int32_t gold, lumber;
    bool hero_token;
} trainingRefund_t;

trainingRefund_t S_TrainingRefund(edict_t const *item);
void S_RefundTrainingCost(trainingRefund_t refund);

#endif
