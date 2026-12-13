// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#define LOAN_MAGIC 0x314e414f4c554d43ULL
#define LOAN_MIN 0x100000ULL
#define LOAN_END 0x1bfe00ULL
#define LOAN_RUNS 12
#define LOAN_PAGE_LIMIT 786432U
#define LOAN_OFFSET 3840U
typedef unsigned long long LoanWord;
typedef struct { unsigned int First, Count; } LoanRun;
typedef struct {
  LoanWord Magic;
  unsigned int Count, Pages;
  LoanRun Runs[LOAN_RUNS];
  LoanWord Check;
} LoanTable;
static inline LoanWord LoanHash (const LoanTable *T) {
  LoanWord H = T->Magic ^ ((LoanWord)T->Count << 32) ^ T->Pages;
  unsigned int I;
  for (I = 0; I < LOAN_RUNS; I++)
    H = (H ^ ((LoanWord)T->Runs[I].First << 32) ^ T->Runs[I].Count) * 1099511628211ULL;
  return H;
}
static inline int LoanValid (const LoanTable *T) {
  unsigned int I, J, Sum = 0;
  if (T->Magic != LOAN_MAGIC || !T->Count || T->Count > LOAN_RUNS || T->Check != LoanHash (T)) return 0;
  for (I = 0; I < T->Count; I++) {
    LoanRun A = T->Runs[I];
    if (A.First < LOAN_MIN || A.First >= LOAN_END || !A.Count || A.Count > LOAN_END - A.First ||
        ((A.First | A.Count) & 511U)) return 0;
    for (J = 0; J < I; J++) {
      LoanRun B = T->Runs[J];
      if (A.First < B.First + B.Count && B.First < A.First + A.Count) return 0;
    }
    Sum += A.Count;
  }
  return Sum == T->Pages && Sum <= LOAN_PAGE_LIMIT;
}
