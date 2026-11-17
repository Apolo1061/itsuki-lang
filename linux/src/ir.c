#include "ir.h"
#include <string.h>

IRModule* ir_module_create(const char* name, int target_bits) {
    IRModule* mod = (IRModule*)calloc(1, sizeof(IRModule));
    if (name) strncpy(mod->name, name, sizeof(mod->name) - 1);
    mod->target_bits = (target_bits == 64) ? 64 : 32;
    return mod;
}

static void ir_inst_free(IRInst* inst) {
    while (inst != NULL) {
        IRInst* next = inst->next;
        if (inst->arg1.str_val) free(inst->arg1.str_val);
        if (inst->arg2.str_val) free(inst->arg2.str_val);
        if (inst->arg3.str_val) free(inst->arg3.str_val);
        free(inst);
        inst = next;
    }
}

static void ir_block_free(IRBlock* block) {
    while (block != NULL) {
        IRBlock* next = block->next;
        ir_inst_free(block->first_inst);
        free(block);
        block = next;
    }
}

static void ir_function_free(IRFunction* func) {
    while (func != NULL) {
        IRFunction* next = func->next;
        ir_block_free(func->first_block);
        free(func);
        func = next;
    }
}

void ir_module_free(IRModule* mod) {
    if (!mod) return;
    ir_function_free(mod->first_func);
    free(mod);
}

IRFunction* ir_function_create(IRModule* mod, const char* name, const char* return_type) {
    if (!mod || !name) return NULL;
    IRFunction* func = (IRFunction*)calloc(1, sizeof(IRFunction));
    strncpy(func->name, name, sizeof(func->name) - 1);
    if (return_type) strncpy(func->return_type, return_type, sizeof(func->return_type) - 1);
    else strcpy(func->return_type, "void");
    func->vreg_counter = 1;

    if (!mod->first_func) {
        mod->first_func = func;
        mod->last_func = func;
    } else {
        mod->last_func->next = func;
        mod->last_func = func;
    }
    return func;
}

IRBlock* ir_block_create(IRFunction* func, const char* label_prefix) {
    if (!func) return NULL;
    IRBlock* block = (IRBlock*)calloc(1, sizeof(IRBlock));
    if (label_prefix) {
        snprintf(block->name, sizeof(block->name), "%s", label_prefix);
    } else {
        snprintf(block->name, sizeof(block->name), "bb_%d", func->vreg_counter++);
    }

    if (!func->first_block) {
        func->first_block = block;
        func->last_block = block;
    } else {
        func->last_block->next = block;
        func->last_block = block;
    }
    return block;
}

IRInst* ir_emit_inst(IRBlock* block, IROpCode op, int dest_vreg, int type_bits, IROperand arg1, IROperand arg2) {
    if (!block) return NULL;
    IRInst* inst = (IRInst*)calloc(1, sizeof(IRInst));
    inst->op = op;
    inst->dest_vreg = dest_vreg;
    inst->type_bits = (type_bits == 64) ? 64 : 32;
    inst->arg1 = arg1;
    inst->arg2 = arg2;

    if (!block->first_inst) {
        block->first_inst = inst;
        block->last_inst = inst;
    } else {
        block->last_inst->next = inst;
        block->last_inst = inst;
    }
    block->inst_count++;
    return inst;
}

IRInst* ir_emit_branch(IRBlock* block, const char* target_label) {
    IROperand target = { IR_VAL_LABEL, 0, strdup(target_label) };
    IROperand none = { IR_VAL_NONE, 0, NULL };
    return ir_emit_inst(block, IR_OP_BR, 0, 0, target, none);
}

IRInst* ir_emit_cond_branch(IRBlock* block, int cond_vreg, const char* true_label, const char* false_label) {
    if (!block) return NULL;
    IRInst* inst = (IRInst*)calloc(1, sizeof(IRInst));
    inst->op = IR_OP_BR_COND;
    inst->arg1.type = IR_VAL_VREG;
    inst->arg1.int_val = cond_vreg;
    inst->arg2.type = IR_VAL_LABEL;
    inst->arg2.str_val = strdup(true_label);
    inst->arg3.type = IR_VAL_LABEL;
    inst->arg3.str_val = strdup(false_label);

    if (!block->first_inst) {
        block->first_inst = inst;
        block->last_inst = inst;
    } else {
        block->last_inst->next = inst;
        block->last_inst = inst;
    }
    block->inst_count++;
    return inst;
}

IRInst* ir_emit_ret(IRBlock* block, IROperand val, int type_bits) {
    IROperand none = { IR_VAL_NONE, 0, NULL };
    return ir_emit_inst(block, IR_OP_RET, 0, type_bits, val, none);
}

static const char* ir_op_to_str(IROpCode op) {
    switch (op) {
        case IR_OP_CONST_INT: return "const";
        case IR_OP_CONST_STR: return "const_str";
        case IR_OP_ALLOCA:    return "alloca";
        case IR_OP_LOAD:      return "load";
        case IR_OP_STORE:     return "store";
        case IR_OP_ADD:       return "add";
        case IR_OP_SUB:       return "sub";
        case IR_OP_MUL:       return "mul";
        case IR_OP_DIV:       return "sdiv";
        case IR_OP_MOD:       return "srem";
        case IR_OP_AND:       return "and";
        case IR_OP_OR:        return "or";
        case IR_OP_XOR:       return "xor";
        case IR_OP_SHL:       return "shl";
        case IR_OP_SHR:       return "shr";
        case IR_OP_CMP_EQ:    return "icmp eq";
        case IR_OP_CMP_NE:    return "icmp ne";
        case IR_OP_CMP_LT:    return "icmp slt";
        case IR_OP_CMP_LE:    return "icmp sle";
        case IR_OP_CMP_GT:    return "icmp sgt";
        case IR_OP_CMP_GE:    return "icmp sge";
        case IR_OP_BR:        return "br";
        case IR_OP_BR_COND:   return "br i1";
        case IR_OP_CALL:      return "call";
        case IR_OP_RET:       return "ret";
        case IR_OP_PHI:       return "phi";
        default:              return "unknown";
    }
}

static void print_operand(const IROperand* op, FILE* out) {
    if (!op || op->type == IR_VAL_NONE) return;
    switch (op->type) {
        case IR_VAL_VREG:
            fprintf(out, "%%v%lld", (long long)op->int_val);
            break;
        case IR_VAL_INT:
            fprintf(out, "%lld", (long long)op->int_val);
            break;
        case IR_VAL_STR:
            fprintf(out, "\"%s\"", op->str_val ? op->str_val : "");
            break;
        case IR_VAL_LABEL:
            fprintf(out, "label %%%s", op->str_val ? op->str_val : "lbl");
            break;
        case IR_VAL_GLOBAL:
            fprintf(out, "@%s", op->str_val ? op->str_val : "g");
            break;
        default:
            break;
    }
}

void ir_dump(const IRModule* mod, FILE* out) {
    if (!mod || !out) return;
    fprintf(out, "; ========================================================\n");
    fprintf(out, ";  Itsuki Intermediate Representation (SSA IR)\n");
    fprintf(out, ";  Target: %s (%d-bit)\n", mod->name, mod->target_bits);
    fprintf(out, "; ========================================================\n\n");

    IRFunction* func = mod->first_func;
    while (func != NULL) {
        fprintf(out, "define %s @%s(", func->return_type[0] ? func->return_type : "void", func->name);
        for (int p = 0; p < func->param_count; p++) {
            if (p > 0) fprintf(out, ", ");
            fprintf(out, "%s %%%s", func->param_types[p], func->param_names[p]);
        }
        fprintf(out, ") {\n");

        IRBlock* block = func->first_block;
        while (block != NULL) {
            fprintf(out, "%s:\n", block->name);
            IRInst* inst = block->first_inst;
            while (inst != NULL) {
                if (inst->op == IR_OP_RET) {
                    fprintf(out, "    ret ");
                    if (inst->arg1.type != IR_VAL_NONE) {
                        fprintf(out, "i%d ", inst->type_bits);
                        print_operand(&inst->arg1, out);
                    } else {
                        fprintf(out, "void");
                    }
                    fprintf(out, "\n");
                } else if (inst->op == IR_OP_BR) {
                    fprintf(out, "    br label %%%s\n", inst->arg1.str_val ? inst->arg1.str_val : "unknown");
                } else if (inst->op == IR_OP_BR_COND) {
                    fprintf(out, "    br i1 %%v%lld, label %%%s, label %%%s\n",
                            (long long)inst->arg1.int_val,
                            inst->arg2.str_val ? inst->arg2.str_val : "true",
                            inst->arg3.str_val ? inst->arg3.str_val : "false");
                } else if (inst->op == IR_OP_STORE) {
                    fprintf(out, "    store i%d ", inst->type_bits);
                    print_operand(&inst->arg1, out);
                    fprintf(out, ", ptr ");
                    print_operand(&inst->arg2, out);
                    fprintf(out, "\n");
                } else if (inst->op == IR_OP_ALLOCA) {
                    fprintf(out, "    %%v%d = alloca i%d, align %d\n", inst->dest_vreg, inst->type_bits, inst->type_bits / 8);
                } else if (inst->op == IR_OP_LOAD) {
                    fprintf(out, "    %%v%d = load i%d, ptr ", inst->dest_vreg, inst->type_bits);
                    print_operand(&inst->arg1, out);
                    fprintf(out, "\n");
                } else {
                    fprintf(out, "    %%v%d = %s i%d ", inst->dest_vreg, ir_op_to_str(inst->op), inst->type_bits);
                    print_operand(&inst->arg1, out);
                    if (inst->arg2.type != IR_VAL_NONE) {
                        fprintf(out, ", ");
                        print_operand(&inst->arg2, out);
                    }
                    fprintf(out, "\n");
                }
                inst = inst->next;
            }
            block = block->next;
        }
        fprintf(out, "}\n\n");
        func = func->next;
    }
}

static int build_expr_ir(ASTNode* node, IRFunction* func, IRBlock* block, int target_bits);

static int build_expr_ir(ASTNode* node, IRFunction* func, IRBlock* block, int target_bits) {
    if (!node || !func || !block) return 0;
    int tbits = (target_bits == 64) ? 64 : 32;

    switch (node->type) {
        case AST_NUMBER: {
            int vreg = func->vreg_counter++;
            IROperand arg1 = { IR_VAL_INT, node->int_value, NULL };
            IROperand none = { IR_VAL_NONE, 0, NULL };
            ir_emit_inst(block, IR_OP_CONST_INT, vreg, tbits, arg1, none);
            return vreg;
        }
        case AST_IDENTIFIER: {
            int vreg = func->vreg_counter++;
            IROperand arg1 = { IR_VAL_GLOBAL, 0, strdup(node->name ? node->name : "var") };
            IROperand none = { IR_VAL_NONE, 0, NULL };
            ir_emit_inst(block, IR_OP_LOAD, vreg, tbits, arg1, none);
            return vreg;
        }
        case AST_BINARY_EXPR: {
            int left_vreg = build_expr_ir(node->left, func, block, target_bits);
            int right_vreg = build_expr_ir(node->right, func, block, target_bits);
            int vreg = func->vreg_counter++;
            IROpCode op = IR_OP_ADD;
            if (node->op_str[0] != '\0') {
                if (strcmp(node->op_str, "==") == 0) op = IR_OP_CMP_EQ;
                else if (strcmp(node->op_str, "!=") == 0) op = IR_OP_CMP_NE;
                else if (strcmp(node->op_str, "<=") == 0) op = IR_OP_CMP_LE;
                else if (strcmp(node->op_str, ">=") == 0) op = IR_OP_CMP_GE;
                else if (strcmp(node->op_str, "&&") == 0) op = IR_OP_AND;
                else if (strcmp(node->op_str, "||") == 0) op = IR_OP_OR;
            } else {
                if (node->op == '+') op = IR_OP_ADD;
                else if (node->op == '-') op = IR_OP_SUB;
                else if (node->op == '*') op = IR_OP_MUL;
                else if (node->op == '/') op = IR_OP_DIV;
                else if (node->op == '%') op = IR_OP_MOD;
                else if (node->op == '&') op = IR_OP_AND;
                else if (node->op == '|') op = IR_OP_OR;
                else if (node->op == '^') op = IR_OP_XOR;
                else if (node->op == '<') op = IR_OP_CMP_LT;
                else if (node->op == '>') op = IR_OP_CMP_GT;
            }
            IROperand arg1 = { IR_VAL_VREG, left_vreg, NULL };
            IROperand arg2 = { IR_VAL_VREG, right_vreg, NULL };
            ir_emit_inst(block, op, vreg, tbits, arg1, arg2);
            return vreg;
        }
        case AST_CALL_EXPR: {
            int vreg = func->vreg_counter++;
            const char* callee_name = node->name ? node->name : (node->callee ? node->callee->name : "func");
            IROperand arg1 = { IR_VAL_GLOBAL, 0, strdup(callee_name) };
            IROperand none = { IR_VAL_NONE, 0, NULL };
            ir_emit_inst(block, IR_OP_CALL, vreg, tbits, arg1, none);
            return vreg;
        }
        default:
            return 0;
    }
}

static void build_stmt_ir(ASTNode* node, IRFunction* func, IRBlock** curr_block, int target_bits) {
    if (!node || !func || !curr_block || !*curr_block) return;
    int tbits = (target_bits == 64) ? 64 : 32;

    switch (node->type) {
        case AST_BLOCK: {
            ASTNode* s = node->statements;
            while (s != NULL) {
                build_stmt_ir(s, func, curr_block, target_bits);
                s = s->next;
            }
            break;
        }
        case AST_VAR_DECLARATION: {
            int vreg = func->vreg_counter++;
            IROperand none = { IR_VAL_NONE, 0, NULL };
            ir_emit_inst(*curr_block, IR_OP_ALLOCA, vreg, tbits, none, none);
            if (node->init_value) {
                int init_v = build_expr_ir(node->init_value, func, *curr_block, target_bits);
                IROperand src = { IR_VAL_VREG, init_v, NULL };
                IROperand dst = { IR_VAL_VREG, vreg, NULL };
                ir_emit_inst(*curr_block, IR_OP_STORE, 0, tbits, src, dst);
            }
            break;
        }
        case AST_RETURN_STATEMENT: {
            if (node->return_value) {
                int ret_v = build_expr_ir(node->return_value, func, *curr_block, target_bits);
                IROperand val = { IR_VAL_VREG, ret_v, NULL };
                ir_emit_ret(*curr_block, val, tbits);
            } else {
                IROperand none = { IR_VAL_NONE, 0, NULL };
                ir_emit_ret(*curr_block, none, 0);
            }
            break;
        }
        case AST_IF: {
            int cond_v = build_expr_ir(node->expr, func, *curr_block, target_bits);
            char true_lbl[64], false_lbl[64], merge_lbl[64];
            int id = func->vreg_counter++;
            snprintf(true_lbl, sizeof(true_lbl), "then_%d", id);
            snprintf(false_lbl, sizeof(false_lbl), "else_%d", id);
            snprintf(merge_lbl, sizeof(merge_lbl), "merge_%d", id);

            ir_emit_cond_branch(*curr_block, cond_v, true_lbl, node->else_branch ? false_lbl : merge_lbl);

            IRBlock* then_b = ir_block_create(func, true_lbl);
            *curr_block = then_b;
            build_stmt_ir(node->body, func, curr_block, target_bits);
            ir_emit_branch(*curr_block, merge_lbl);

            if (node->else_branch) {
                IRBlock* else_b = ir_block_create(func, false_lbl);
                *curr_block = else_b;
                build_stmt_ir(node->else_branch, func, curr_block, target_bits);
                ir_emit_branch(*curr_block, merge_lbl);
            }

            IRBlock* merge_b = ir_block_create(func, merge_lbl);
            *curr_block = merge_b;
            break;
        }
        case AST_EXPR_STATEMENT: {
            if (node->expr) {
                build_expr_ir(node->expr, func, *curr_block, target_bits);
            }
            break;
        }
        default:
            break;
    }
}

static void build_function_ir(ASTNode* node, IRModule* mod) {
    if (!node || node->type != AST_FUNCTION_DECLARATION || !node->body) return;
    IRFunction* func = ir_function_create(mod, node->name, node->type_name);

    ASTNode* param = node->params;
    while (param != NULL && func->param_count < 16) {
        strncpy(func->param_names[func->param_count], param->name ? param->name : "p", 63);
        strncpy(func->param_types[func->param_count], param->type_name ? param->type_name : "int", 63);
        func->param_count++;
        param = param->next;
    }

    IRBlock* entry = ir_block_create(func, "entry");
    IRBlock* curr = entry;
    build_stmt_ir(node->body, func, &curr, mod->target_bits);
}

static void scan_ast_for_ir(ASTNode* node, IRModule* mod) {
    while (node != NULL) {
        if (node->type == AST_PROGRAM) {
            scan_ast_for_ir(node->children, mod);
        } else if (node->type == AST_FUNCTION_DECLARATION) {
            build_function_ir(node, mod);
        } else if (node->type == AST_CLASS) {
            ASTNode* m = node->body;
            while (m != NULL) {
                if (m->type == AST_FUNCTION_DECLARATION) build_function_ir(m, mod);
                m = m->next;
            }
        } else if (node->type == AST_NAMESPACE || node->type == AST_IMPORT) {
            scan_ast_for_ir(node->children, mod);
        }
        node = node->next;
    }
}

IRModule* ir_build_from_ast(ASTNode* root, int target_bits) {
    if (!root) return NULL;
    IRModule* mod = ir_module_create("itsuki_module", target_bits);
    scan_ast_for_ir(root, mod);
    return mod;
}

int ir_optimize(IRModule* mod) {
    if (!mod) return 0;
    int opt_count = 0;
    IRFunction* func = mod->first_func;
    while (func != NULL) {
        IRBlock* block = func->first_block;
        while (block != NULL) {
            IRInst* inst = block->first_inst;
            while (inst != NULL) {
                // Constant Folding básico a nivel de IR: const + const
                if ((inst->op == IR_OP_ADD || inst->op == IR_OP_SUB || inst->op == IR_OP_MUL) &&
                    inst->arg1.type == IR_VAL_INT && inst->arg2.type == IR_VAL_INT) {
                    int64_t res = 0;
                    if (inst->op == IR_OP_ADD) res = inst->arg1.int_val + inst->arg2.int_val;
                    else if (inst->op == IR_OP_SUB) res = inst->arg1.int_val - inst->arg2.int_val;
                    else if (inst->op == IR_OP_MUL) res = inst->arg1.int_val * inst->arg2.int_val;
                    inst->op = IR_OP_CONST_INT;
                    inst->arg1.int_val = res;
                    inst->arg2.type = IR_VAL_NONE;
                    opt_count++;
                }
                inst = inst->next;
            }
            block = block->next;
        }
        func = func->next;
    }
    return opt_count;
}
