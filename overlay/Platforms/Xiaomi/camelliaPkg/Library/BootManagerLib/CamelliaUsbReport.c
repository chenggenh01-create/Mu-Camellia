// SPDX-License-Identifier: BSD-2-Clause-Patent
// MT6833 MUSB device-mode PIO. Register layout and interrupt semantics:
// MiCode/camellia-r-oss, drivers/misc/mediatek/usb20/{mtk_musb_reg.h,
// musbhsdma.h,mtk_qmu.h,musb_gadget_ep0.c,mt6833/usb20.c}.
#include "CamelliaUsbReport.h"
#include <Library/BaseLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/IoLib.h>
#include <Library/PrintLib.h>
#include <Library/TimerLib.h>

#define UDC                  0x11200000U
#define FADDR                (UDC + 0x00)
#define POWER                (UDC + 0x01)
#define INTRTX               (UDC + 0x02)
#define INTRTXE              (UDC + 0x06)
#define INTRRXE              (UDC + 0x08)
#define INTRUSB              (UDC + 0x0A)
#define INTRUSBE             (UDC + 0x0B)
#define EPINDEX              (UDC + 0x0E)
#define CSR0                 (UDC + 0x12)
#define COUNT0               (UDC + 0x18)
#define FIFO0                (UDC + 0x20)
#define DEVCTL               (UDC + 0x60)
#define HWVERS               (UDC + 0x6C)
#define L1INTM               (UDC + 0xA4)
#define HSDMA_CTL(N)         (UDC + 0x204 + 0x10 * (N))
#define QMU_RXCSR(N)         (UDC + 0x810 + 0x10 * (N))
#define QMU_TXCSR(N)         (UDC + 0xA00 + 0x10 * (N))
#define QMU_GCSR             (UDC + 0xB00)

#define SOFTCONN             BIT6
#define HSENAB               BIT5
#define ENABLE_SUSPEND       BIT0
#define BUS_RESET            BIT2
#define BUS_DISCONNECT       BIT5
#define DEVCTL_HOST_MODE     BIT2
#define DEVCTL_VBUS_VALID    (BIT4 | BIT3)
#define QMU_QUEUE_HIF_ENABLE 0x01FF01FFU
#define RXRDY                BIT0
#define TXRDY                BIT1
#define SENTSTALL            BIT2
#define DATAEND              BIT3
#define SETUPEND             BIT4
#define SENDSTALL            BIT5
#define ACK_RX               BIT6
#define ACK_SETUPEND         BIT7
#define FLUSH_FIFO           BIT8
#define PACKET_SIZE          64U
#define PAGE_BYTES           100U
#define FIRST_PAGE           16U


#define PE_MIB 736U
#define PE_CHUNK 4096U
#define PE_BYTES (PE_MIB << 20)
STATIC UINT8 *mPages[PE_MIB];
STATIC UINT32 mReceived;
STATIC UINT32 mState; // 0 absent, 1 receiving, 2 verify requested, 3 verified, 4 bad digest, 5 start
STATIC UINT32 mPartial;
STATIC UINT32 mStartWait;

STATIC VOID
PeSetup (VOID)
{
  UINTN I;
  if (mState != 0) return;
  for (I = 0; I < PE_MIB; I++) {
    mPages[I] = AllocatePages (256);
    if (mPages[I] == NULL) {
      while (I != 0) FreePages (mPages[--I], 256);
      return;
    }
  }
  mState = 1;
}

EFI_STATUS
PeRead (UINTN Off, UINTN Size, UINT8 *Buffer)
{
  if (mState != 5 || Off > PE_BYTES || Size > PE_BYTES - Off) return EFI_INVALID_PARAMETER;
  while (Size) {
    UINTN Within = Off & 0xfffff;
    UINTN N = MIN (Size, 0x100000 - Within);
    CopyMem (Buffer, mPages[Off >> 20] + Within, N);
    Buffer += N;
    Off += N;
    Size -= N;
  }
  return EFI_SUCCESS;
}

typedef enum {
  EpSetup, EpReceive, EpPrepareIn, EpTransmit, EpStatus
} EP0_PHASE;

typedef struct {
  CONST CHAR8 *Report;
  UINTN Length;
  CHAR8 Metadata[56];
  UINT8 Reply[2 + 2 * PAGE_BYTES];
  UINTN ReplyLength;
  UINTN Sent;
  BOOLEAN NeedsZlp;
  EP0_PHASE Phase;
  UINT8 Address;
  UINT8 Configuration;
  INT16 NextAddress;
  INT16 NextConfiguration;
} REPORT_DEVICE;

// One bus-powered vendor interface. No endpoints other than the default
// control pipe and no host-to-device application payloads.
// Microsoft OS 1.0 descriptors for the read-only report interface.
STATIC CONST UINT8 mOsString[] = {
  0x12, 0x03, 0x4D, 0x00, 0x53, 0x00, 0x46, 0x00, 0x54, 0x00, 0x31, 0x00,
  0x30, 0x00, 0x30, 0x00, 0x21, 0x00,
};
STATIC CONST UINT8 mCompatId[] = {
  0x28, 0x00, 0x00, 0x00, 0x00, 0x01, 0x04, 0x00, 0x01, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x57, 0x49, 0x4E, 0x55, 0x53, 0x42,
  0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
  0x00, 0x00, 0x00, 0x00,
};
STATIC CONST UINT8 mInterfaceGuid[] = {
  0x8E, 0x00, 0x00, 0x00, 0x00, 0x01, 0x05, 0x00, 0x01, 0x00, 0x84, 0x00,
  0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x28, 0x00, 0x44, 0x00, 0x65, 0x00,
  0x76, 0x00, 0x69, 0x00, 0x63, 0x00, 0x65, 0x00, 0x49, 0x00, 0x6E, 0x00,
  0x74, 0x00, 0x65, 0x00, 0x72, 0x00, 0x66, 0x00, 0x61, 0x00, 0x63, 0x00,
  0x65, 0x00, 0x47, 0x00, 0x55, 0x00, 0x49, 0x00, 0x44, 0x00, 0x00, 0x00,
  0x4E, 0x00, 0x00, 0x00, 0x7B, 0x00, 0x38, 0x00, 0x32, 0x00, 0x34, 0x00,
  0x30, 0x00, 0x62, 0x00, 0x65, 0x00, 0x61, 0x00, 0x31, 0x00, 0x2D, 0x00,
  0x32, 0x00, 0x63, 0x00, 0x38, 0x00, 0x38, 0x00, 0x2D, 0x00, 0x34, 0x00,
  0x62, 0x00, 0x38, 0x00, 0x36, 0x00, 0x2D, 0x00, 0x61, 0x00, 0x66, 0x00,
  0x34, 0x00, 0x35, 0x00, 0x2D, 0x00, 0x36, 0x00, 0x31, 0x00, 0x30, 0x00,
  0x64, 0x00, 0x34, 0x00, 0x66, 0x00, 0x39, 0x00, 0x35, 0x00, 0x62, 0x00,
  0x38, 0x00, 0x33, 0x00, 0x31, 0x00, 0x7D, 0x00, 0x00, 0x00,
};
STATIC CONST UINT8 mDevice[] = {
  18, 1, 0x00, 0x02, 0, 0, 0, PACKET_SIZE, 0x09, 0x12, 0x01, 0x00,
  0x01, 0x01, 1, 2, 3, 1
};
STATIC CONST UINT8 mConfiguration[] = {
  9, 2, 18, 0, 1, 1, 0, 0x80, 50, 9, 4, 0, 0, 0, 0xFF, 0, 0, 4
};
STATIC CONST UINT8 mQualifier[] = {10, 6, 0x00, 0x02, 0, 0, 0, PACKET_SIZE, 1, 0};
STATIC CONST UINT8 mLang[] = {4, 3, 0x09, 0x04};

STATIC UINTN
StringReply (REPORT_DEVICE *Dev, CONST CHAR8 *Text, UINTN Length)
{
  UINTN I;
  if (Length > PAGE_BYTES) return 0;
  Dev->Reply[0] = (UINT8)(2 + 2 * Length);
  Dev->Reply[1] = 3;
  for (I = 0; I < Length; I++) {
    Dev->Reply[2 + 2 * I] = (UINT8)Text[I];
    Dev->Reply[3 + 2 * I] = 0;
  }
  return Dev->Reply[0];
}

STATIC UINTN
GetDescriptor (REPORT_DEVICE *Dev, UINT16 Value, UINT16 Lang)
{
  UINT8 Type = (UINT8)(Value >> 8);
  UINT8 Index = (UINT8)Value;
  UINTN Offset;
  CONST CHAR8 *Text;

  if (Type == 3) {
    if (Index == 0) {
      if (Lang != 0) return 0;
      CopyMem (Dev->Reply, mLang, sizeof (mLang));
      return sizeof (mLang);
    }
    if (Lang != 0x0409) return 0;
    switch (Index) {
      case 1: Text = "Mu-Silicium"; break;
      case 2: Text = "Camellia UEFI report"; break;
      case 3: Text = "camellia00000001"; break;
      case 4: Text = Dev->Metadata; break;
      default:
        if (Index < FIRST_PAGE) return 0;
        Offset = (Index - FIRST_PAGE) * PAGE_BYTES;
        if (Offset >= Dev->Length) return 0;
        return StringReply (Dev, Dev->Report + Offset, MIN (PAGE_BYTES, Dev->Length - Offset));
    }
    return StringReply (Dev, Text, AsciiStrLen (Text));
  }
  if ((Index != 0) || (Lang != 0)) return 0;
  switch (Type) {
    case 1:
      CopyMem (Dev->Reply, mDevice, sizeof (mDevice));
      return sizeof (mDevice);
    case 2:
    case 7: // With no data endpoints the other-speed configuration is identical.
      CopyMem (Dev->Reply, mConfiguration, sizeof (mConfiguration));
      Dev->Reply[1] = Type;
      return sizeof (mConfiguration);
    case 6:
      CopyMem (Dev->Reply, mQualifier, sizeof (mQualifier));
      return sizeof (mQualifier);
    default:
      return 0;
  }
}

STATIC VOID
CancelControl (REPORT_DEVICE *Dev)
{
  Dev->Phase = EpSetup;
  Dev->NextAddress = -1;
  Dev->NextConfiguration = -1;
}

STATIC VOID
SendPacket (REPORT_DEVICE *Dev)
{
  UINTN Count = MIN (Dev->ReplyLength - Dev->Sent, PACKET_SIZE);
  UINTN I;
  UINT16 Csr = TXRDY;
  for (I = 0; I < Count; I++) {
    MmioWrite8 (FIFO0, Dev->Reply[Dev->Sent++]);
  }
  // A short response ending on a packet boundary needs a terminating ZLP
  // only if the host asked for more. wLength itself terminates a full read.
  if ((Dev->Sent == Dev->ReplyLength) && (!Dev->NeedsZlp || (Count == 0))) {
    Csr |= DATAEND;
    Dev->Phase = EpStatus;
  } else {
    Dev->Phase = EpTransmit;
  }
  MmioWrite16 (CSR0, Csr);
}

STATIC VOID
HandleSetup (REPORT_DEVICE *Dev)
{
  UINT8 S[8];
  UINTN I;
  UINT16 Value;
  UINT16 Index;
  UINT16 Length;
  UINTN Available = 0;
  BOOLEAN Ack = FALSE;

  CancelControl (Dev);
  if (MmioRead8 (COUNT0) != sizeof (S)) {
    MmioWrite16 (CSR0, ACK_RX | SENDSTALL);
    return;
  }
  for (I = 0; I < sizeof (S); I++) S[I] = MmioRead8 (FIFO0);
  Value = (UINT16)(S[2] | (S[3] << 8));
  Index = (UINT16)(S[4] | (S[5] << 8));
  Length = (UINT16)(S[6] | (S[7] << 8));

  if (S[0] == 0xC0 && S[1] == 0x50 && Length == 16 && !Value && !Index && Dev->Configuration == 1) {
    UINT32 Info[4] = {0x31455043, mState, mReceived, PE_BYTES};
    CopyMem (Dev->Reply, Info, sizeof (Info));
    Available = sizeof (Info);
  } else if (S[0] == 0x40 && S[1] == 0x51 && Length == PE_CHUNK &&
             Dev->Configuration == 1 && mState == 1 && mReceived < PE_BYTES &&
             (((UINT32)Index << 16) | Value) == mReceived / PE_CHUNK) {
    mPartial = 0;
    Dev->Phase = EpReceive;
    MmioWrite16 (CSR0, ACK_RX);
    return;
  } else if (S[0] == 0x40 && !Value && !Index && !Length && Dev->Configuration == 1 &&
             S[1] == 0x52 && mState == 1 && mReceived == PE_BYTES) {
    mState = 2;
    Ack = TRUE;
  } else if (S[0] == 0x40 && !Value && !Index && !Length && Dev->Configuration == 1 &&
             S[1] == 0x53 && mState == 3) {
    mStartWait = 1;
    Ack = TRUE;
  } else if ((S[0] == 0x80) && (S[1] == 6) && (Value == 0x03EE) && (Index == 0)) {
    Available = sizeof (mOsString);
    CopyMem (Dev->Reply, mOsString, Available);
  } else if ((S[0] == 0xC0) && (S[1] == 0x21) && (Value == 0) && (Index == 4)) {
    Available = sizeof (mCompatId);
    CopyMem (Dev->Reply, mCompatId, Available);
  } else if ((S[0] == 0xC1) && (S[1] == 0x21) && (Value == 0) && (Index == 5)) {
    Available = sizeof (mInterfaceGuid);
    CopyMem (Dev->Reply, mInterfaceGuid, Available);
  } else if ((S[0] == 0x80) && (S[1] == 6)) {
    Available = GetDescriptor (Dev, Value, Index);
  } else if ((S[0] == 0) && (S[1] == 5) && (Value <= 127) && (Index == 0) &&
             (Length == 0) && (Dev->Configuration == 0)) {
    Dev->NextAddress = (INT16)Value;
    Ack = TRUE;
  } else if ((S[0] == 0) && (S[1] == 9) && (Value <= 1) && (Index == 0) &&
             (Length == 0) && (Dev->Address != 0)) {
    Dev->NextConfiguration = (INT16)Value;
    Ack = TRUE;
  } else if ((S[0] == 0x80) && (S[1] == 8) && (Value == 0) && (Index == 0) && (Length == 1)) {
    Dev->Reply[0] = Dev->Configuration;
    Available = 1;
  } else if ((S[0] == 0x81) && (S[1] == 10) && (Value == 0) && (Index == 0) &&
             (Length == 1) && (Dev->Configuration == 1)) {
    Dev->Reply[0] = 0;
    Available = 1;
  } else if ((S[0] == 1) && (S[1] == 11) && (Value == 0) && (Index == 0) &&
             (Length == 0) && (Dev->Configuration == 1)) {
    Ack = TRUE;
  } else if ((S[1] == 0) && (Value == 0) && (Length == 2) &&
             (((S[0] == 0x80) && (Index == 0)) ||
              ((S[0] == 0x81) && (Index == 0) && (Dev->Configuration == 1)) ||
              ((S[0] == 0x82) && ((Index == 0) || (Index == 0x80))))) {
    Dev->Reply[0] = Dev->Reply[1] = 0;
    Available = 2;
  }

  if (Ack || ((Available != 0) && (Length == 0))) {
    Dev->Phase = EpStatus;
    MmioWrite16 (CSR0, ACK_RX | DATAEND | ((S[0] & BIT7) ? TXRDY : 0));
  } else if (Available != 0) {
    Dev->ReplyLength = MIN (Available, Length);
    Dev->Sent = 0;
    Dev->NeedsZlp = (Available < Length) && ((Available % PACKET_SIZE) == 0);
    Dev->Phase = EpPrepareIn;
    MmioWrite16 (CSR0, ACK_RX);
  } else {
    // MT6833 expects DATAEND for a setup with no data stage, even on STALL.
    MmioWrite16 (CSR0, ACK_RX | SENDSTALL | ((Length == 0) ? DATAEND : 0));
  }
}

STATIC VOID
ResetDeviceState (REPORT_DEVICE *Dev)
{
  CancelControl (Dev);
  Dev->Address = 0;
  Dev->Configuration = 0;
  MmioWrite8 (FADDR, 0);
}

STATIC VOID
PollControl (REPORT_DEVICE *Dev)
{
  UINT8 Bus = MmioRead8 (INTRUSB) & (BUS_RESET | BUS_DISCONNECT);
  UINT16 EpIrq = MmioRead16 (INTRTX) & BIT0;
  UINT16 Csr;

  if (Bus != 0) MmioWrite8 (INTRUSB, Bus); // MT6833 status is W1C.
  if (EpIrq != 0) MmioWrite16 (INTRTX, EpIrq);
  if (Bus != 0) ResetDeviceState (Dev);
  Csr = MmioRead16 (CSR0);
  if ((Csr & SENTSTALL) != 0) {
    MmioWrite16 (CSR0, 0);
    CancelControl (Dev);
    Csr = MmioRead16 (CSR0);
  }
  if ((Csr & SETUPEND) != 0) {
    MmioWrite16 (CSR0, ACK_SETUPEND);
    CancelControl (Dev);
    Csr = MmioRead16 (CSR0);
  }
  if ((Csr & DATAEND) != 0) return;

  if (Dev->Phase == EpStatus) {
    if ((EpIrq == 0) && ((Csr & RXRDY) == 0)) return;
    // Apply SET_ADDRESS only after its status IN packet was acknowledged.
    if (Dev->NextAddress >= 0) {
      Dev->Address = (UINT8)Dev->NextAddress;
      MmioWrite8 (FADDR, Dev->Address);
    }
    if (Dev->NextConfiguration >= 0) Dev->Configuration = (UINT8)Dev->NextConfiguration;
    CancelControl (Dev);
    if (((Csr & RXRDY) != 0) && (MmioRead8 (COUNT0) == 0)) {
      MmioWrite16 (CSR0, ACK_RX);
      return;
    }
  }
  if (Dev->Phase == EpReceive && (Csr & RXRDY)) {
    UINTN I;
    if (MmioRead8 (COUNT0) != 64 || mPartial >= PE_CHUNK || mReceived >= PE_BYTES || mState != 1) {
      CancelControl (Dev);
      MmioWrite16 (CSR0, ACK_RX | SENDSTALL);
      return;
    }
    UINT8 *Dst = mPages[mReceived >> 20] + (mReceived & 0xfffff) + mPartial;
    for (I = 0; I < 64; I++) Dst[I] = MmioRead8 (FIFO0);
    mPartial += 64;
    if (mPartial == PE_CHUNK) {
      mReceived += PE_CHUNK;
      Dev->Phase = EpStatus;
      MmioWrite16 (CSR0, ACK_RX | DATAEND);
    } else {
      MmioWrite16 (CSR0, ACK_RX);
    }
    return;
  }
  if ((Dev->Phase == EpSetup) && ((Csr & RXRDY) != 0)) {
    HandleSetup (Dev);
  } else if ((Dev->Phase == EpPrepareIn) && ((Csr & (RXRDY | TXRDY)) == 0)) {
    SendPacket (Dev);
  } else if ((Dev->Phase == EpTransmit) && ((Csr & TXRDY) == 0) && (EpIrq != 0)) {
    SendPacket (Dev);
  }
}

STATIC BOOLEAN
ControllerIdle (VOID)
{
  UINTN N;
  // The Linux handoff gadget exposes only EP0. An enabled DMA channel,
  // queue or modem HIF path contradicts that contract. Leave its owner alone.
  if ((MmioRead32 (QMU_GCSR) & QMU_QUEUE_HIF_ENABLE) != 0) return FALSE;
  for (N = 0; N < 8; N++) {
    if (((MmioRead16 (HSDMA_CTL (N)) & BIT0) != 0) ||
        ((MmioRead32 (QMU_RXCSR (N)) & BIT15) != 0) ||
        ((MmioRead32 (QMU_TXCSR (N)) & BIT15) != 0)) {
      return FALSE;
    }
  }
  return TRUE;
}


// SHA-256 for a fixed, whole-MiB media image. One extra padding block.
#define PE_R(X,N) (((X) >> (N)) | ((X) << (32-(N))))
STATIC BOOLEAN
PeDigest (VOID)
{
  STATIC CONST UINT32 K[64] = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
  };
  UINT32 H[8] = { 0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU, 0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U };
  STATIC CONST UINT32 Expected[8] = {
    0xe1f70783,0x75023f28,0x82c01377,0xdcd20583,0x45890f24,0x077f3e2d,0x9b4d9b50,0x484bd3f7
  };
  UINT32 Off, I;
  for (Off = 0; Off <= PE_BYTES; Off += 64) {
    UINT32 W[64];
    UINT32 A=H[0],B=H[1],C=H[2],D=H[3],E=H[4],F=H[5],G=H[6],Z=H[7];
    if (Off == PE_BYTES) {
      W[0] = 0x80000000U;
      for (I = 1; I < 14; I++) W[I] = 0;
      W[14] = PE_BYTES >> 29;
      W[15] = PE_BYTES << 3;
    } else {
      CONST UINT8 *P = mPages[Off >> 20] + (Off & 0xfffff);
      for (I = 0; I < 16; I++, P += 4)
        W[I] = ((UINT32)P[0]<<24) | ((UINT32)P[1]<<16) | ((UINT32)P[2]<<8) | P[3];
    }
    for (I = 16; I < 64; I++) {
      UINT32 X=W[I-15], Y=W[I-2];
      W[I]=W[I-16]+(PE_R(X,7)^PE_R(X,18)^(X>>3))+W[I-7]+(PE_R(Y,17)^PE_R(Y,19)^(Y>>10));
    }
    for (I = 0; I < 64; I++) {
      UINT32 T=Z+(PE_R(E,6)^PE_R(E,11)^PE_R(E,25))+((E&F)^(~E&G))+K[I]+W[I];
      UINT32 U=(PE_R(A,2)^PE_R(A,13)^PE_R(A,22))+((A&B)^(A&C)^(B&C));
      Z=G; G=F; F=E; E=D+T; D=C; C=B; B=A; A=T+U;
    }
    H[0]+=A; H[1]+=B; H[2]+=C; H[3]+=D; H[4]+=E; H[5]+=F; H[6]+=G; H[7]+=Z;
  }
  for (I=0; I<8; I++) if (H[I]!=Expected[I]) return FALSE;
  return TRUE;
}

BOOLEAN
CamelliaUsbServeReport (IN CONST CHAR8 *Report, IN UINTN Length)
{
  REPORT_DEVICE Dev;
  UINT16 Version;
  UINT8 Role;
  UINT32 Crc;
  if ((Report == NULL) || (Length > CAMELLIA_USB_REPORT_LIMIT)) return FALSE;
  // Caller has already verified the live handoff marker, clock and memory map.
  Version = MmioRead16 (HWVERS);
  Role = MmioRead8 (DEVCTL);
  // HM is the active protocol role. BDEVICE identifies the cable side and
  // can be clear for an A-peripheral after a USB OTG role change.
  if ((Version == 0) || (Version == MAX_UINT16) || (Role == MAX_UINT8) ||
      ((Role & (DEVCTL_HOST_MODE | DEVCTL_VBUS_VALID)) != DEVCTL_VBUS_VALID) || !ControllerIdle ()) {
    return FALSE;
  }
  PeSetup ();
  ZeroMem (&Dev, sizeof (Dev));
  Dev.Report = Report;
  Dev.Length = Length;
  Crc = Length == 0 ? 0 : CalculateCrc32 ((VOID *)Report, Length);
  AsciiSPrint (Dev.Metadata, sizeof (Dev.Metadata), "CAMELLIA-USB/1 %u %u %08x",
               (UINT32)Length, (UINT32)((Length + PAGE_BYTES - 1) / PAGE_BYTES), Crc);

  // Poll the core status latches. Mask Linux's interrupt routing and expose
  // no previously configured non-control endpoints or DMA descriptors.
  MmioWrite32 (L1INTM, 0);
  MmioWrite8 (POWER, MmioRead8 (POWER) & ~SOFTCONN);
  MicroSecondDelay (250000);
  MmioWrite8 (EPINDEX, 0);
  MmioWrite16 (INTRTXE, BIT0);
  MmioWrite16 (INTRRXE, 0);
  MmioWrite8 (INTRUSBE, BUS_RESET | BUS_DISCONNECT);
  MmioWrite8 (INTRUSB, MmioRead8 (INTRUSB) & (BUS_RESET | BUS_DISCONNECT));
  MmioWrite16 (INTRTX, MmioRead16 (INTRTX) & BIT0);
  MmioWrite16 (CSR0, FLUSH_FIFO);
  ResetDeviceState (&Dev);
  MmioWrite8 (POWER, HSENAB | SOFTCONN | ENABLE_SUSPEND);
  for (;;) {
    PollControl (&Dev);
    if (Dev.Phase == EpSetup && mState == 2) mState = PeDigest () ? 3 : 4;
    if (Dev.Phase == EpSetup && mStartWait && mState == 3) {
      mState = 5;
      MicroSecondDelay (50000);
      MmioWrite8 (POWER, MmioRead8 (POWER) & ~SOFTCONN);
      return TRUE;
    }
    if (Dev.Phase == EpSetup) MicroSecondDelay (2);
  }
}
