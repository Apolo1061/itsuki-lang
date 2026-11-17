#ifndef ITSUKI_IR_H
#define ITSUKI_IR_H

#include "ast.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    IR_OP_NONE = 0,
    IR_OP_CONST_INT,
    IR_OP_CONST_STR,
    IR_OP_ALLOCA,
    IR_OP_LOAD,
    IR_OP_STORE,
    IR_OP_ADD,
    IR_OP_SUB,
    IR_OP_MUL,
    IR_OP_DIV,
    IR_OP_MOD,
    IR_OP_AND,
    IR_OP_OR,
    IR_OP_XOR,
    IR_OP_SHL,
    IR_OP_SHR,
    IR_OP_CMP_EQ,
    IR_OP_CMP_NE,
    IR_OP_CMP_LT,
    IR_OP_CMP_LE,
    IR_OP_CMP_GT,
    IR_OP_CMP_GE,
    IR_OP_BR,
    IR_OP_BR_COND,
    IR_OP_LABEL,
    IR_OP_CALL,
    IR_OP_RET,
    IR_OP_PHI
} IROpCode;

typedef enum {
    IR_VAL_NONE = 0,
    IR_VAL_VREG,
    IR_VAL_INT,
    IR_VAL_STR,
    IR_VAL_LABEL,
    IR_VAL_GLOBAL
} IRValType;

typedef struct IROperand {
    IRValType type;
    int64_t int_val;
    char* str_val;
} IROperand;

typedef struct IRInst {
    IROpCode op;
    int dest_vreg;
    int type_bits; // 32 o 64
    IROperand arg1;
    IROperand arg2;
    IROperand arg3;
    int line;
    struct IRInst* next;
} IRInst;

typedef struct IRBlock {
    char name[64];
    IRInst* first_inst;
    IRInst* last_inst;
    int inst_count;
    struct IRBlock* next;
} IRBlock;

typedef struct IRFunction {
    char name[128];
    char return_type[64];
    int param_count;
    char param_names[16][64];
    char param_types[16][64];
    int vreg_counter;
    IRBlock* first_block;
    IRBlock* last_block;
    struct IRFunction* next;
} IRFunction;

typedef struct IRModule {
    char name[128];
    int target_bits;
    IRFunction* first_func;
    IRFunction* last_func;
} IRModule;

IRModule* ir_module_create(const char* name, int target_bits);
void ir_module_free(IRModule* mod);

IRFunction* ir_function_create(IRModule* mod, const char* name, const char* return_type);
IRBlock* ir_block_create(IRFunction* func, const char* label_prefix);

IRInst* ir_emit_inst(IRBlock* block, IROpCode op, int dest_vreg, int type_bits, IROperand arg1, IROperand arg2);
IRInst* ir_emit_branch(IRBlock* block, const char* target_label);
IRInst* ir_emit_cond_branch(IRBlock* block, int cond_vreg, const char* true_label, const char* false_label);
IRInst* ir_emit_ret(IRBlock* block, IROperand val, int type_bits);

IRModule* ir_build_from_ast(ASTNode* root, int target_bits);
void ir_dump(const IRModule* mod, FILE* out);
int ir_optimize(IRModule* mod);

#ifdef __cplusplus
}
#endif

#endif // ITSUKI_IR_H

