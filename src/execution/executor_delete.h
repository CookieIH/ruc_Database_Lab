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
#include "index/index_manager.h"

class DeleteExecutor : public AbstractExecutor {
private:
    TabMeta tab_;                   // 表的元数据
    std::vector<Condition> conds_;  // delete的条件
    RmFileHandle* fh_;              // 表的数据文件句柄
    std::vector<Rid> rids_;         // 需要删除的记录的位置
    std::string tab_name_;          // 表名称
    SmManager* sm_manager_;
    size_t cursor_ = 0;             // 当前删除到 rids_ 的位置

public:
    DeleteExecutor(SmManager* sm_manager,
                   const std::string& tab_name,
                   std::vector<Condition> conds,
                   std::vector<Rid> rids,
                   Context* context) {
        sm_manager_ = sm_manager;
        tab_name_ = tab_name;
        tab_ = sm_manager_->db_.get_table(tab_name);
        fh_ = sm_manager_->fhs_.at(tab_name).get();
        conds_ = std::move(conds);
        rids_ = std::move(rids);
        context_ = context;
    }

    /**
     * @brief 按 rids_ 删除记录，并按 (key, rid) 删除它在每个索引中的项。
     * @note 同一 key 在普通索引中可能对应多条记录，只能删掉属于当前记录的那一条。
     */
    std::unique_ptr<RmRecord> next() override {
        if (cursor_ >= rids_.size()) {
            return nullptr;
        }

        Rid rid = rids_[cursor_++];
        
        // 【事务关键】备份即将删除的旧记录，存入事务的 write_set，用于回滚
        auto record = fh_->get_record(rid, context_);
        RmRecord old_record(*record);
        Transaction* txn = context_ ? context_->transaction() : nullptr;
        if (txn != nullptr) {
            txn->write_set().emplace_back(WType::DELETE_TUPLE, tab_name_, rid, old_record);
        }

        // 维护索引：删记录的同时删掉索引项
        for (const auto& index : tab_.indexes) {
            std::string ix_name = sm_manager_->get_index_manager()->make_index_name(tab_name_, index.cols);
            auto it = sm_manager_->indexes_.find(ix_name);
            if (it != sm_manager_->indexes_.end()) {
                auto ix = it->second.get();
                std::vector<char> key = index.make_key(record->data);
                ix->delete_entry(key.data(), rid, txn);
            }
        }

        // 真正从文件删掉
        fh_->delete_record(rid, context_);

        return nullptr; // 删除操作通常不返回记录给上层
    }

    Rid& rid() override { return abstract_rid_; }
};
