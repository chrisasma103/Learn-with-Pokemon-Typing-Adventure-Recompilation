#pragma once

typedef struct Cpu Cpu;

void pta_save_init(void);
void pta_read_backup(Cpu *c);
void pta_write_backup(Cpu *c);
