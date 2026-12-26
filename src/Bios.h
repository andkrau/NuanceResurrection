#ifndef BIOS_H
#define BIOS_H

#include "basetypes.h"

class MPE;

typedef void (*NuonBiosHandler)(MPE &);

void InitBios(MPE &mpe);
void BiosPoll(MPE &mpe);
void BiosPauseMsg(MPE &mpe);
void KPrintAppend(const char* const buf);
uint32 PatchJumptable(const uint32 vectorAddress, uint32 newEntry);

struct BiosInfo {
    unsigned short major_version;
    unsigned short minor_version;
    unsigned short vm_revision;
    unsigned short oem_revision;
    char *info_string;
    char *date_string;
    unsigned int HAL_version;
};

//BIOS Memory Map

#define MAX_RECV_HANDLERS (88U)

#define MINIBIOS_QUEUE2_TAIL_ADDRESS (0x20101C18U)
#define MINIBIOS_INTVEC1_HANDLER_ADDRESS (0x20301FF4U)
#define MINIBIOS_INTVEC2_HANDLER_ADDRESS (0x20301C1AU)
#define MINIBIOS_ENTRY_POINT (0x20301A80U)
#define MINIBIOS_SPINWAIT_ADDRESS (0x20301ACEU)

#define MINIBIOSX_QUEUE2_TAIL_ADDRESS (0x20100C18U)
#define MINIBIOSX_INTVEC1_HANDLER_ADDRESS (0x20300FF4U)
#define MINIBIOSX_INTVEC2_HANDLER_ADDRESS (0x20300C12U)
#define MINIBIOSX_SPINWAIT_ADDRESS (0x20300ACAU)

#define MEDIAWAITING_ADDRESS (0x80000804U)

#define MPERUNMEDIAMPE_ADDRESS (0x80760308U)

#define INTVEC1_HANDLER_ADDRESS (0x8076037AU)
#define INTVEC2_HANDLER_ADDRESS (0x80760480U)

#define ISR_EXIT_HOOK_ADDRESS (0x807FFC90U)

// As with the VM Labs BIOS, the level 2 handler queues comm packets and raises this level 1 interrupt, whose
// handler calls the program's comm receive handlers (vmlabs_bios2.dis 8078a0c0, 8078a260)
#define BIOS_COMMRECV_QUEUE_INTERRUPT (1U << 3)

// bios.s calls the program's interrupt and comm receive handlers on an interrupt stack, as the VM Labs BIOS
// does: r31 = $807ABCD0 unless r31 is on it already (bios_istack_low/high; vmlabs_bios2.dis 8078c040-8078c058)
#define BIOS_ISR_STACK_LOW (0x807AB4D0U)
#define BIOS_ISR_STACK_TOP (0x807ABCD0U)

//BIOS comm receive queue (head and tail offsets, head first)
#define COMMRECV_QUEUE_HEAD_ADDRESS (0x800009D0U)
#define COMMRECV_PACKET_AVAILABLE_ADDRESS (0x807FFCE8U)
#define ENVIRONMENT_ADDRESS (0x807FFCF0U)
#define SCRATCH_MEM_ADDRESS (0x807FFD00U)
#define CYCLE_COUNTER_ADDRESS (0x807FFDBCU)
#define VIDEO_FIELD_COUNTER_ADDRESS (0x807FFDC0U)
#define LAST_VIDEO_CONFIG_FIELD_COUNTER_ADDRESS (0x807FFDC4U)
#define NUM_INSTALLED_COMMRECV_HANDLERS_ADDRESS (0x807FFDC8U)
#define BIOS_VIDEO_ISR_ADDRESS (0x807FFDCCU)
#define INTERRUPT_VECTOR_ADDRESS (0x807FFDD0U)
#define COMMRECV_HANDLER_LIST_ADDRESS (0x807FFE50U)
#define MPE_THREAD_RETURN_ADDRESS (0x807FFF60U)
#define CONTROLLER_ADDRESS (0x807FFF70U)
#define CONTROLLER_CHANGED_BIT (0x80000000U)
#define CONTROLLER_STATUS_BIT (0x40000000U)
#define CONTROLLER_MANUFACTURER_ID_MASK (0x3FC00000U)
#define CONTROLLER_PROPERTIES_MASK (0x003FFFFFU)
// + CTRLR_ANALOG1 (the joystick's X/Y axes feed d1.xAxis / d2.yAxis)
#define KEYBOARD_JOYSTICK_PROPERTIES (CTRLR_STDBUTTONS | CTRLR_DPAD | CTRLR_SHOULDER | CTRLR_EXTBUTTONS | CTRLR_ANALOG1)

/* defines for interrupt vector numbers */
#define kIntrVideo      31
#define kIntrSystimer1  30
#define kIntrSystimer0  29
#define kIntrGPIO       28
#define kIntrAudio      27
#define kIntrHost       26
#define kIntrDebug      25
#define kIntrMBDone     24
#define kIntrDCTDone    23
#define kIntrIIC        20
#define kIntrSystimer2  16
#define kIntrCommXmit    5
#define kIntrCommRecv    4
#define kIntrSoftware    1
#define kIntrException   0

/* flags for _MemAlloc and _MemAdd */
#define kMemSDRAM  1
#define kMemSysRam 2
#define kMemKernel 4

#define kPollContinue    0
#define kPollSaveExit    1
#define kPollDisplayMsg  2
#define kPollPauseMsg    3

#endif
