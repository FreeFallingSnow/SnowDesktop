#include "widget_storage_transaction.h"

#include "common/utf8.h"

#include <algorithm>
#include <utility>

namespace snowdesktop::widget_runtime
{
WidgetStorageTransaction::WidgetStorageTransaction(
    const StorageMap& source, std::string instancePrefix)
    : candidate_(source),
      instancePrefix_(std::move(instancePrefix))
{
}

void WidgetStorageTransaction::SelectPrefix(std::string prefix)
{
    instancePrefix_ = std::move(prefix);
}

bool WidgetStorageTransaction::ValidateKey(
    std::string_view key, std::string& error) const
{
    if (key.empty() || key.size() > kMaximumKeyBytes ||
        key.find('\0') != std::string_view::npos || !utf8::IsValid(key))
    {
        error = "key must contain 1 to 128 bytes of valid UTF-8";
        return false;
    }
    return true;
}

bool WidgetStorageTransaction::ValidateHostMetadataKey(
    std::string_view key, std::string& error) const
{
    if (!key.starts_with("__host.") || key.size() > 512 ||
        key.find('\0') != std::string_view::npos || !utf8::IsValid(key))
    {
        error = "host metadata key is invalid";
        return false;
    }
    return true;
}

bool WidgetStorageTransaction::ConsumeOperation(std::string& error)
{
    if (operationCount_ >= kMaximumOperations)
    {
        error = "transaction exceeds the 1024 operation limit";
        return false;
    }
    ++operationCount_;
    return true;
}

std::string WidgetStorageTransaction::FullKey(std::string_view key) const
{
    std::string result = instancePrefix_;
    result.push_back('.');
    result.append(key);
    return result;
}

void WidgetStorageTransaction::RememberOriginal(const std::string& fullKey,
    StorageMap::const_iterator found)
{
    if (originals_.contains(fullKey)) return;
    writtenPrefixes_.insert(instancePrefix_);
    if (found == candidate_.end()) originals_.emplace(fullKey, std::nullopt);
    else originals_.emplace(fullKey, found->second);
}

std::optional<std::string> WidgetStorageTransaction::Get(
    std::string_view key, std::string& error) const
{
    error.clear();
    if (!ValidateKey(key, error)) return std::nullopt;
    const auto found = candidate_.find(FullKey(key));
    if (found == candidate_.end()) return std::nullopt;
    return found->second;
}

bool WidgetStorageTransaction::Set(std::string key, std::string value,
    bool& changed, std::string& error)
{
    changed = false;
    error.clear();
    if (!ConsumeOperation(error) || !ValidateKey(key, error)) return false;
    if (value.size() > kMaximumValueBytes ||
        (!value.empty() && !utf8::IsValid(value)))
    {
        error = "value must be at most 65536 bytes of valid UTF-8";
        return false;
    }
    const std::string fullKey = FullKey(key);
    const auto found = candidate_.find(fullKey);
    if (found != candidate_.end() && found->second == value) return true;
    RememberOriginal(fullKey, found);
    candidate_[fullKey] = std::move(value);
    changed = true;
    return true;
}

bool WidgetStorageTransaction::Remove(std::string_view key,
    bool& changed, std::string& error)
{
    changed = false;
    error.clear();
    if (!ConsumeOperation(error) || !ValidateKey(key, error)) return false;
    const std::string fullKey = FullKey(key);
    const auto found = candidate_.find(fullKey);
    if (found == candidate_.end()) return true;
    RememberOriginal(fullKey, found);
    candidate_.erase(found);
    changed = true;
    return true;
}

std::optional<std::string> WidgetStorageTransaction::GetHostMetadata(
    std::string_view key, std::string& error) const
{
    error.clear();
    if (!ValidateHostMetadataKey(key, error)) return std::nullopt;
    const auto found = candidate_.find(FullKey(key));
    if (found == candidate_.end()) return std::nullopt;
    return found->second;
}

bool WidgetStorageTransaction::SetHostMetadata(
    std::string key, std::string value,
    bool& changed, std::string& error)
{
    changed = false;
    error.clear();
    if (!ValidateHostMetadataKey(key, error))
        return false;
    if (value.size() > kMaximumValueBytes ||
        (!value.empty() && !utf8::IsValid(value)))
    {
        error = "host metadata value is invalid";
        return false;
    }
    const std::string fullKey = FullKey(key);
    const auto found = candidate_.find(fullKey);
    if (found != candidate_.end() && found->second == value) return true;
    RememberOriginal(fullKey, found);
    candidate_[fullKey] = std::move(value);
    changed = true;
    return true;
}

bool WidgetStorageTransaction::RemoveHostMetadata(
    std::string_view key, bool& changed, std::string& error)
{
    changed = false;
    error.clear();
    if (!ValidateHostMetadataKey(key, error))
        return false;
    const std::string fullKey = FullKey(key);
    const auto found = candidate_.find(fullKey);
    if (found == candidate_.end()) return true;
    RememberOriginal(fullKey, found);
    candidate_.erase(found);
    changed = true;
    return true;
}

bool WidgetStorageTransaction::ValidateCommit(std::string& error) const
{
    error.clear();
    // CommitStoragePreview validates a prebuilt candidate without staging
    // any operations through this object.
    if (writtenPrefixes_.empty()) return ValidateQuota(instancePrefix_, error);
    for (const auto& owner : writtenPrefixes_)
        if (!ValidateQuota(owner, error)) return false;
    return true;
}

bool WidgetStorageTransaction::ValidateQuota(const std::string& owner, std::string& error) const
{
    const std::string prefix = owner + ".";
    std::size_t keys = 0;
    std::size_t bytes = 0;
    for (const auto& [key, value] : candidate_)
    {
        if (!key.starts_with(prefix)) continue;
        const std::string_view relative(key.data() + prefix.size(),
            key.size() - prefix.size());
        if (relative == "__host" || relative.starts_with("__host."))
            continue;
        ++keys;
        bytes += key.size() + value.size();
        if (keys > kMaximumKeys || bytes > kMaximumInstanceBytes)
        {
            error = "widget storage quota exceeded";
            return false;
        }
    }
    return true;
}

bool WidgetStorageTransaction::Changed() const noexcept
{
    for (const auto& [key, original] : originals_)
    {
        const auto found = candidate_.find(key);
        if (original)
        {
            if (found == candidate_.end() || found->second != *original)
                return true;
        }
        else if (found != candidate_.end()) return true;
    }
    return false;
}

StorageMap WidgetStorageTransaction::TakeCandidate()
{
    return std::move(candidate_);
}
}
