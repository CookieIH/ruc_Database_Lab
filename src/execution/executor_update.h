// Copyright (c) 2023-2027 Renmin University of China
// SPDX-License-Identifier: MulanPSL-2.0

#pragma once

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "common/common.h"
#include "common/defs.h"
#include "common/errors.h"
#include "executor_abstract.h"
#include "record/rm_defs.h"
#include "record/rm_file_handle.h"
#include "system/sm_manager.h"
#include "system/sm_meta.h"


class UpdateExecutor : public AbstractExecutor {
private:
    TabMeta tab_;
    std::vector<Condition> conds_;
    RmFileHandle* fh_;
    std::vector<Rid> rids_;
    std::string tab_name_;
    std::vector<SetClause> set_clauses_;
    SmManager* sm_manager_;
    size_t cursor_ = 0; // 用于遍历 rids_
    Rid current_rid_;

public:
    UpdateExecutor(SmManager* sm_manager,
                   const std::string& tab_name,
                   std::vector<SetClause> set_clauses,
                   std::vector<Condition> conds,
                   std::vector<Rid> rids,
                   Context* context) {
        sm_manager_ = sm_manager;
        tab_name_ = tab_name;
        set_clauses_ = std::move(set_clauses);
        tab_ = sm_manager_->db_.get_table(tab_name);
        fh_ = sm_manager_->fhs_.at(tab_name).get();
        conds_ = std::move(conds);
        rids_ = std::move(rids);
        context_ = context;
    }
    /**
     * @brief 按 rids_ 逐条更新记录，并维护表上的全部索引。
     * @throws DuplicateKeyError 新值与某个唯一索引中已有的 key 冲突。抛出前，发生冲突的这一行
     *         （记录本身以及它在所有索引中的项）必须恢复原状。
     * @note 把一行的唯一键更新为它原来的值不算冲突。
     */
    std::unique_ptr<RmRecord> next() override {
        if (cursor_ >= rids_.size()) {
            return nullptr; // 所有记录都处理完了
        }

        // 1. 获取当前要更新的记录
        current_rid_ = rids_[cursor_++];
        Rid rid = current_rid_;
        auto record = fh_->get_record(rid, context_);

        // 2. 【事务关键】备份旧记录，存入事务的 write_set，用于回滚
        RmRecord old_record(*record); // 直接在栈上拷贝一份旧记录
        Transaction* txn = context_ ? context_->transaction() : nullptr;
        if (txn != nullptr) {
            // 直接传 old_record 对象，而不是指针
            txn->write_set().emplace_back(WType::UPDATE_TUPLE, tab_name_, rid, old_record);
        }

        // 3. 遍历 SET 子句，修改新记录
        for (const auto& set : set_clauses_) {
            std::string col_name = set.lhs.col_name; // 获取列名
            auto col = *tab_.get_col(col_name); 

            // 根据 Value 的类型写入数据
            if (set.rhs.type == TYPE_INT) {
                memcpy(record->data + col.offset, &set.rhs.int_val, sizeof(int));
            } else if (set.rhs.type == TYPE_FLOAT) {
                memcpy(record->data + col.offset, &set.rhs.float_val, sizeof(float));
            } else if (set.rhs.type == TYPE_STRING) {
                memset(record->data + col.offset, 0, col.len);
                memcpy(record->data + col.offset, set.rhs.str_val.c_str(),
                       std::min((size_t)col.len, set.rhs.str_val.length()));
            }
        }

        // 4. 维护索引（先删旧键，插新键）
        for (const auto& index : tab_.indexes) {
            std::string ix_name = sm_manager_->get_index_manager()->make_index_name(tab_name_, index.cols);
            auto it = sm_manager_->indexes_.find(ix_name);
            if (it != sm_manager_->indexes_.end()) {
                auto ix = it->second.get();
                // 删旧键
                std::vector<char> old_key = index.make_key(old_record.data);
                ix->delete_entry(old_key.data(), rid, txn);
                // 插新键
                std::vector<char> new_key = index.make_key(record->data);
                ix->insert_entry(new_key.data(), rid, txn);
            }
        }

        // 5. 将更新后的记录写回表文件
        fh_->update_record(rid, record->data, context_);

        // 6. 返回修改后的记录
        return record;
    }

    Rid& rid() override {
        return current_rid_;
    }
};
