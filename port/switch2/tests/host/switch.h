/* As much of libounce as nx_posix.c, nx_audio.c, nx_input.c and nx_log.c need to run on a PC, for port/switch2/tests/run.sh. */
#pragma once
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <time.h>
typedef uint8_t u8; typedef uint16_t u16; typedef uint32_t u32; typedef uint64_t u64; typedef int16_t s16; typedef int32_t s32; typedef int64_t s64;
typedef u32 Result; typedef u32 Handle;
#define R_FAILED(r) ((r) != 0)
#define R_SUCCEEDED(r) ((r) == 0)
#define CUR_THREAD_HANDLE 0
#define BIT(n) (1U << (n))
#define BITL(n) (1UL << (n))
typedef pthread_mutex_t Mutex; /* all zero is a free one here too */
static inline void mutexLock(Mutex *m) { pthread_mutex_lock(m); }
static inline void mutexUnlock(Mutex *m) { pthread_mutex_unlock(m); }
typedef pthread_cond_t CondVar;
static inline Result condvarWait(CondVar *c, Mutex *m) { return (Result)pthread_cond_wait(c, m); }
static inline Result condvarWakeAll(CondVar *c) { return (Result)pthread_cond_broadcast(c); }
static inline void randomGet(void *out, size_t n) { for (size_t i = 0; i < n; i++) ((u8 *)out)[i] = (u8)(i * 37 + 11); }
static inline void svcSleepThread(s64 ns) { nanosleep(&(struct timespec){ ns / 1000000000, ns % 1000000000 }, NULL); }
static inline Result svcSetThreadPriority(Handle h, u32 p) { (void)h, (void)p; return 0; }

typedef struct AudioOutBuffer { struct AudioOutBuffer *next; void *buffer; u64 buffer_size, data_size, data_offset; } AudioOutBuffer;
Result audoutInitialize(void); void audoutExit(void); Result audoutStartAudioOut(void); Result audoutStopAudioOut(void);
Result audoutAppendAudioOutBuffer(AudioOutBuffer *); Result audoutGetReleasedAudioOutBuffer(AudioOutBuffer **, u32 *);
Result audoutWaitPlayFinish(AudioOutBuffer **, u32 *, u64);

enum { HidNpadButton_A = 1, HidNpadButton_B = 2, HidNpadButton_X = 4, HidNpadButton_Y = 8, HidNpadButton_StickL = 16, HidNpadButton_StickR = 32,
       HidNpadButton_L = 64, HidNpadButton_R = 128, HidNpadButton_ZL = 256, HidNpadButton_ZR = 512, HidNpadButton_Plus = 1024,
       HidNpadButton_Minus = 2048, HidNpadButton_Left = 4096, HidNpadButton_Up = 8192, HidNpadButton_Right = 16384, HidNpadButton_Down = 32768 };
enum { HidNpadStyleSet_NpadStandard = 31, PadPointerSide_None = 0, PadPointerSide_Left = 1, PadPointerSide_Right = 2 };
enum { HidKeyboardModifier_Control = 1, HidKeyboardModifier_Shift = 2, HidKeyboardModifier_LeftAlt = 4, HidKeyboardModifier_RightAlt = 8, HidKeyboardModifier_CapsLock = 256 };
typedef struct { s32 x, y; } HidAnalogStickState;
typedef struct { int unused; } PadState;
typedef struct { bool active, engaged; int side; s32 x, y, delta_x, delta_y, wheel_delta_y; u32 buttons_cur, buttons_old; } PadPointer;
typedef struct { u64 sampling_number; s32 x, y, delta_x, delta_y, wheel_delta_x, wheel_delta_y; u32 buttons, attributes; } HidMouseState;
typedef struct { u64 sampling_number, modifiers, keys[4]; } HidKeyboardState;
typedef struct { u64 delta_time; u32 attributes, finger_id, x, y, diameter_x, diameter_y, rotation_angle, reserved; } HidTouchState;
typedef struct { u64 sampling_number; s32 count; u32 reserved; HidTouchState touches[16]; } HidTouchScreenState;
typedef struct { u8 selectors[8]; } HidNmouseButtonConfigJoyRightJcms;
typedef struct { u8 selectors[8]; } HidNmouseButtonConfigJoyLeftJcms;
/* What the test says the devices show. */
extern struct { u64 held; HidAnalogStickState stick[2]; PadPointer joycon; HidTouchScreenState touch; HidKeyboardState keys; HidMouseState mouse; u64 ns; } fake;
static inline void padConfigureInput(u32 n, u32 s) { (void)n, (void)s; }
static inline void padInitializeDefault(PadState *p) { (void)p; }
static inline void padUpdate(PadState *p) { (void)p; }
static inline u64 padGetButtons(PadState const *p) { (void)p; return fake.held; }
static inline HidAnalogStickState padGetStickPos(PadState const *p, unsigned i) { (void)p; return fake.stick[i]; }
static inline Result padPointerInitialize(PadPointer *p, s32 w, s32 h) { (void)p, (void)w, (void)h; return 0; }
static inline void padPointerUpdate(PadPointer *p, PadState const *s) { (void)s; *p = fake.joycon; }
static inline void hidInitializeTouchScreen(void) {}
static inline void hidInitializeMouse(void) {}
static inline void hidInitializeKeyboard(void) {}
static inline Result hidSetNmouseButtonConfigJoyRightJcms(HidNmouseButtonConfigJoyRightJcms const *c) { (void)c; return 0; }
static inline Result hidSetNmouseButtonConfigJoyLeftJcms(HidNmouseButtonConfigJoyLeftJcms const *c) { (void)c; return 0; }
static inline size_t hidGetMouseStates(HidMouseState *s, size_t n) { (void)n; *s = fake.mouse; return fake.mouse.sampling_number != 0; }
static inline size_t hidGetKeyboardStates(HidKeyboardState *s, size_t n) { (void)n; *s = fake.keys; return 1; }
static inline size_t hidGetTouchScreenStates(HidTouchScreenState *s, size_t n) { (void)n; *s = fake.touch; return 1; }
static inline u64 armGetSystemTick(void) { return fake.ns; }
static inline u64 armTicksToNs(u64 t) { return t; }
