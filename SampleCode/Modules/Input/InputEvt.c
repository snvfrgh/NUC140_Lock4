#include "InputEvt.h"
#include "Irq.h"
#include <stddef.h>

static void _InputEvt_QueueClear(InputEvt_Queue *q) {
    q->head  = 0;
    q->tail  = 0;
    q->count = 0;
}

void InputEvt_QueueInit(InputEvt_Queue *q, volatile uint32_t *time_buf, volatile uint8_t *code_buf, uint8_t cap) {
    q->time_ms = time_buf;
    q->code    = code_buf;
    q->cap     = cap;
    _InputEvt_QueueClear(q);
}

// 僅由背景呼叫 (主程式讀出時關中斷，不會插進來)；滿了丟最舊的
static void _InputEvt_QueuePush(InputEvt_Queue *q, uint8_t code, uint32_t time_ms) {
    if (q->cap == 0) return;                    // 尚未 Init：不記錄 (cap - 1 會變 0xFF，寫出陣列外)
    uint8_t wrap = (uint8_t)(q->cap - 1u);
    if (q->count == q->cap) {
        q->tail = (uint8_t)((q->tail + 1u) & wrap);
        q->count--;
    }
    q->code[q->head]    = code;
    q->time_ms[q->head] = time_ms;
    q->head = (uint8_t)((q->head + 1u) & wrap);
    q->count++;
}

bool InputEvt_QueuePop(InputEvt_Queue *q, uint8_t *code, uint32_t *time_ms) {
    bool has_event = false;
    uint32_t irq = Irq_Lock();                  // 讀取與移除一起做，背景寫入不會插在中間
    if (q->count > 0) {                         // cap = 0 時 count 必為 0，不會用到 cap - 1
        if (code != NULL)    *code    = q->code[q->tail];
        if (time_ms != NULL) *time_ms = q->time_ms[q->tail];
        q->tail = (uint8_t)((q->tail + 1u) & (uint8_t)(q->cap - 1u));
        q->count--;
        has_event = true;
    }
    Irq_Unlock(irq);
    return has_event;
}

void InputEvt_ClearAll(InputEvt_Queues *qs) {
    _InputEvt_QueueClear(&qs->press);
    _InputEvt_QueueClear(&qs->release);
    _InputEvt_QueueClear(&qs->event);
    _InputEvt_QueueClear(&qs->tap);
}

void InputEvt_KeyReset(InputEvt_Key *k, bool is_down, uint32_t now) {
    k->down       = is_down;
    k->long_fired = false;
    k->down_count = 0;
    k->up_count   = 0;
    k->since_ms   = now;
    k->hold_ms    = 0;
    k->press_ms   = now;                        // 重置時已按住的鍵，從現在起算按住時間
}

// 選單模式按下、兩種模式的放開都要連續 INPUT_EVT_DEBOUNCE_MS 次一致；按下後的彈跳因此不會誤判為放開
InputEvt_Edge InputEvt_KeyStep(InputEvt_Key *k, bool raw, uint8_t needed_down, uint32_t now) {
    if (!k->down) {
        // --- 尚未按住：累計連續按下 ---
        if (!raw) {
            k->down_count = 0;
            return INPUT_EDGE_NONE;
        }
        if (k->down_count == 0) k->since_ms = now;
        if (k->down_count < INPUT_EVT_DEBOUNCE_MS) k->down_count++;
        if (k->down_count < needed_down) return INPUT_EDGE_NONE;
        k->down       = true;
        k->long_fired = false;
        k->down_count = 0;
        k->up_count   = 0;
        k->hold_ms    = 0;
        k->press_ms   = k->since_ms;
        return INPUT_EDGE_PRESS;
    }
    // --- 按住中：累計連續放開 ---
    k->hold_ms++;
    if (raw) {
        k->up_count = 0;
        return INPUT_EDGE_NONE;
    }
    if (k->up_count == 0) k->since_ms = now;
    k->up_count++;
    if (k->up_count < INPUT_EVT_DEBOUNCE_MS) return INPUT_EDGE_NONE;
    k->down       = false;
    k->long_fired = false;
    k->up_count   = 0;
    return INPUT_EDGE_RELEASE;
}

void InputEvt_PushEdge(InputEvt_Queues *qs, const InputEvt_Key *k, uint8_t code, InputEvt_Edge edge) {
    if (edge == INPUT_EDGE_PRESS) {
        _InputEvt_QueuePush(&qs->press, code, k->since_ms);
        _InputEvt_QueuePush(&qs->event, (uint8_t)(code | INPUT_EVT_CODE_PRESS), k->since_ms);
    } else if (edge == INPUT_EDGE_RELEASE) {
        _InputEvt_QueuePush(&qs->tap, code, k->since_ms - k->press_ms);
        _InputEvt_QueuePush(&qs->release, code, k->since_ms);
        _InputEvt_QueuePush(&qs->event, code, k->since_ms);
    }
}
