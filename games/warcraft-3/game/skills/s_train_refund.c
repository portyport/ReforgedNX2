#include "s_train_refund.h"

#define WC3_TRAIN_REFUND_RATE 1.0 // fraction; 1.29.2's Misc TrainRefundRate; used when the data has no key

trainingRefund_t S_TrainingRefund(edict_t const *item) {
    UnitBalance_t const *balance = item->data.UnitBalance;
    if (!balance) return (trainingRefund_t){0};
    trainingRefund_t refund = { .player = G_GetPlayerByNumber(item->s.player) };
    refund.hero_token = G_UnitHasFlag(item, UNIT_FLAG_TRAINING_TOKEN);
    if (refund.hero_token) return refund;
    /* TrainRefundRate applies regardless of the cancelled item's position in the queue. */
    refund.gold = G_CancelRefund("TrainRefundRate", WC3_TRAIN_REFUND_RATE, balance->goldCost);
    refund.lumber = G_CancelRefund("TrainRefundRate", WC3_TRAIN_REFUND_RATE, balance->lumberCost);
    return refund;
}

void S_RefundTrainingCost(trainingRefund_t refund) {
    player_t *player = refund.player;
    if (!player) return;
    if (refund.hero_token) {
        player->stats[PLAYERSTATE_RESOURCE_HERO_TOKENS]++;
        return;
    }
    player->stats[PLAYERSTATE_RESOURCE_GOLD] =
        G_ClampResource((int32_t)player->stats[PLAYERSTATE_RESOURCE_GOLD] + refund.gold);
    player->stats[PLAYERSTATE_RESOURCE_LUMBER] =
        G_ClampResource((int32_t)player->stats[PLAYERSTATE_RESOURCE_LUMBER] + refund.lumber);
}
