// ZArchiveHandler.cpp

#include "../../SevenZip/CPP/7zip/Archive/StdAfx.h"

#include "../../SevenZip/CPP/Common/ComTry.h"
#include "../../SevenZip/CPP/Common/MyCom.h"
#include "../../SevenZip/CPP/Common/StringConvert.h"
#include "../../SevenZip/CPP/7zip/ICoder.h"
#include "../../SevenZip/CPP/Windows/PropVariant.h"
#include "../../SevenZip/CPP/7zip/Archive/Common/ItemNameUtils.h"
#include "../../SevenZip/CPP/7zip/Common/RegisterArc.h"

#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

#include "zarchive/zarchivecommon.h"
#include "zarchive/zarchivereader.h"
#include "zarchive/zarchivewriter.h"

#include <algorithm>
#include <cstdint>
#include <istream>
#include <limits>
#include <memory>
#include <streambuf>
#include <string>
#include <string_view>
#include <vector>

using namespace NWindows;

namespace NArchive {
namespace NZARCHIVE {

static const UINT kPathCodePage = 1252;

class CSevenZipStreamBuf final : public std::streambuf
{
public:
  explicit CSevenZipStreamBuf(IInStream *stream)
  {
    _stream = stream;
    if (!_stream)
      return;

    UInt64 position;
    if (FAILED(_stream->Seek(0, STREAM_SEEK_END, &_size)))
      return;
    if (FAILED(_stream->Seek(0, STREAM_SEEK_SET, &position)) || position != 0)
      return;

    _position = 0;
    _valid = true;
  }

  bool IsValid() const { return _valid; }
  UInt64 GetSize() const { return _size; }

protected:
  std::streamsize xsgetn(char *data, std::streamsize count) override
  {
    if (!_valid || !data || count <= 0 || _position > _size)
      return 0;

    const UInt64 requested = static_cast<UInt64>(count);
    const UInt64 available = _size - _position;
    UInt64 remaining = std::min(requested, available);
    if (remaining == 0)
      return 0;

    UInt64 position;
    if (FAILED(_stream->Seek(static_cast<Int64>(_position), STREAM_SEEK_SET, &position)) ||
        position != _position)
      return 0;

    std::streamsize total = 0;
    while (remaining != 0)
    {
      const UInt32 chunk = static_cast<UInt32>(std::min<UInt64>(
          remaining, std::numeric_limits<UInt32>::max()));
      UInt32 processed = 0;
      const HRESULT result = _stream->Read(data + total, chunk, &processed);
      if (FAILED(result) || processed > chunk)
        break;
      if (processed == 0)
        break;

      _position += processed;
      remaining -= processed;
      total += processed;
      if (result != S_OK)
        break;
    }
    return total;
  }

  pos_type seekoff(
      off_type offset,
      std::ios_base::seekdir direction,
      std::ios_base::openmode /* mode */) override
  {
    UInt64 base;
    switch (direction)
    {
      case std::ios_base::beg: base = 0; break;
      case std::ios_base::cur: base = _position; break;
      case std::ios_base::end: base = _size; break;
      default: return pos_type(off_type(-1));
    }

    UInt64 position;
    if (!ApplyOffset(base, offset, position) || !SetPosition(position))
      return pos_type(off_type(-1));
    return pos_type(static_cast<off_type>(position));
  }

  pos_type seekpos(
      pos_type position,
      std::ios_base::openmode /* mode */) override
  {
    const off_type offset = static_cast<off_type>(position);
    if (offset < 0 || !SetPosition(static_cast<UInt64>(offset)))
      return pos_type(off_type(-1));
    return position;
  }

private:
  static bool ApplyOffset(UInt64 base, off_type offset, UInt64 &result)
  {
    if (offset >= 0)
    {
      const UInt64 delta = static_cast<UInt64>(offset);
      if (delta > std::numeric_limits<UInt64>::max() - base)
        return false;
      result = base + delta;
      return true;
    }

    const UInt64 delta = static_cast<UInt64>(-(offset + 1)) + 1;
    if (delta > base)
      return false;
    result = base - delta;
    return true;
  }

  bool SetPosition(UInt64 position)
  {
    if (!_valid || position > _size ||
        position > static_cast<UInt64>(std::numeric_limits<Int64>::max()))
      return false;

    UInt64 actualPosition;
    if (FAILED(_stream->Seek(static_cast<Int64>(position), STREAM_SEEK_SET, &actualPosition)) ||
        actualPosition != position)
      return false;
    _position = position;
    return true;
  }

  CMyComPtr<IInStream> _stream;
  UInt64 _size = 0;
  UInt64 _position = 0;
  bool _valid = false;
};

class CSevenZipIStream final : public std::istream
{
public:
  explicit CSevenZipIStream(IInStream *stream) : std::istream(nullptr), _buffer(stream)
  {
    rdbuf(&_buffer);
    clear();
    if (!_buffer.IsValid())
      setstate(std::ios_base::badbit);
  }

  bool IsValid() const { return _buffer.IsValid(); }
  UInt64 GetSize() const { return _buffer.GetSize(); }

private:
  CSevenZipStreamBuf _buffer;
};

struct CItem
{
  std::string Path;
  bool IsDirectory = false;
  UInt64 Size = 0;
};

static bool IsSafeName(std::string_view name)
{
  return !name.empty() && name != "." && name != ".." &&
      name.find('/') == std::string_view::npos &&
      name.find('\\') == std::string_view::npos &&
      name.find('\0') == std::string_view::npos;
}

static bool IsSafePath(std::string_view path)
{
  if (path.empty() || path.front() == '/' || path.back() == '/')
    return false;

  size_t componentStart = 0;
  for (size_t i = 0; i <= path.size(); i++)
  {
    if (i != path.size() && path[i] != '/')
      continue;

    const std::string_view component = path.substr(componentStart, i - componentStart);
    if (!IsSafeName(component))
      return false;
    componentStart = i + 1;
  }
  return true;
}

static HRESULT WriteStream(ISequentialOutStream *stream, const Byte *data, UInt32 size)
{
  while (size != 0)
  {
    UInt32 processed = 0;
    RINOK(stream->Write(data, size, &processed));
    if (processed == 0 || processed > size)
      return E_FAIL;
    data += processed;
    size -= processed;
  }
  return S_OK;
}

static void GetDisplayPath(const std::string &path, NCOM::CPropVariant &prop)
{
  // ZArchive specifies Windows-1252 path bytes and ASCII case folding.
  AString encoded;
  encoded.SetFrom_Chars_SizeT(path.data(), path.size());
  UString unicode = MultiByteToUnicodeString(encoded, kPathCodePage);
  NItemName::ReplaceToOsSlashes_Remove_TailSlash(unicode, true);
  prop = unicode;
}

static HRESULT GetUpdatePath(
    IArchiveUpdateCallback *updateCallback,
    UInt32 index,
    bool isDirectory,
    std::string &path)
{
  NCOM::CPropVariant prop;
  RINOK(updateCallback->GetProperty(index, kpidPath, &prop));
  if (prop.vt != VT_BSTR || !prop.bstrVal)
    return E_INVALIDARG;

  UString unicode;
  unicode.SetFromBstr(prop.bstrVal);
  NItemName::ReplaceSlashes_OsToUnix(unicode);
  if (unicode.IsEmpty())
    return E_INVALIDARG;
  for (unsigned i = 0; i < unicode.Len(); i++)
    if (unicode[i] == 0)
      return E_INVALIDARG;

  if (isDirectory)
  {
    while (!unicode.IsEmpty() && unicode.Back() == L'/')
      unicode.DeleteBack();
  }
  else if (unicode.Back() == L'/')
    return E_INVALIDARG;

  AString encoded;
  UnicodeStringToMultiByte2(encoded, unicode, kPathCodePage);
  path.assign(static_cast<const char *>(encoded), encoded.Len());
  return IsSafePath(path) ? S_OK : E_INVALIDARG;
}

struct COutputContext
{
  ISequentialOutStream *Stream = nullptr;
  UInt64 BytesWritten = 0;
  HRESULT Result = S_OK;
};

static void NewOutputFile(const int32_t /* partIndex */, void * /* ctx */)
{
}

static void WriteOutputData(const void *data, size_t length, void *ctx)
{
  COutputContext *context = static_cast<COutputContext *>(ctx);
  if (FAILED(context->Result))
    return;
  if (!context->Stream)
  {
    context->Result = E_INVALIDARG;
    return;
  }

  const Byte *current = static_cast<const Byte *>(data);
  while (length != 0)
  {
    const UInt32 chunk = static_cast<UInt32>(std::min<size_t>(
        length, std::numeric_limits<UInt32>::max()));
    UInt32 processed = 0;
    const HRESULT result = context->Stream->Write(current, chunk, &processed);
    if (result != S_OK || processed == 0 || processed > chunk)
    {
      context->Result = FAILED(result) ? result : E_FAIL;
      return;
    }
    if (processed > std::numeric_limits<UInt64>::max() - context->BytesWritten)
    {
      context->Result = E_FAIL;
      return;
    }
    context->BytesWritten += processed;
    current += processed;
    length -= processed;
  }
}

Z7_CLASS_IMP_CHandler_IInArchive_1(IOutArchive)
  std::unique_ptr<ZArchiveReader> _reader;
  std::vector<CItem> _items;
  UInt64 _archiveSize = 0;

  HRESULT BuildItems()
  {
    struct CWorkItem
    {
      ZArchiveNodeHandle Handle;
      std::string Path;
    };

    std::vector<CWorkItem> pending;
    pending.push_back({0, std::string()});

    while (!pending.empty())
    {
      CWorkItem work = std::move(pending.back());
      pending.pop_back();
      const UInt32 entryCount = _reader->GetDirEntryCount(work.Handle);
      for (UInt32 i = 0; i < entryCount; i++)
      {
        ZArchiveReader::DirEntry entry;
        if (!_reader->GetDirEntry(work.Handle, i, entry) || !IsSafeName(entry.name))
          return E_FAIL;

        CItem item;
        item.Path = work.Path;
        if (!item.Path.empty())
          item.Path += '/';
        item.Path.append(entry.name.data(), entry.name.size());
        item.IsDirectory = entry.isDirectory;
        item.Size = entry.isFile ? entry.size : 0;
        if (_items.size() >= std::numeric_limits<UInt32>::max())
          return E_FAIL;
        _items.push_back(item);

        if (entry.isDirectory)
        {
          const ZArchiveNodeHandle child = _reader->LookUp(item.Path, false, true);
          if (child == ZARCHIVE_INVALID_NODE)
            return E_FAIL;
          pending.push_back({child, std::move(item.Path)});
        }
      }
    }
    return S_OK;
  }

public:
  static const Byte kProps[];
  static const Byte kArcProps[];
};

const Byte CHandler::kProps[] =
{
  kpidPath,
  kpidIsDir,
  kpidSize
};

const Byte CHandler::kArcProps[] =
{
  kpidPhySize
};

IMP_IInArchive_Props
IMP_IInArchive_ArcProps

Z7_COM7F_IMF(CHandler::GetArchiveProperty(PROPID propID, PROPVARIANT *value))
{
  COM_TRY_BEGIN
  NCOM::CPropVariant prop;
  if (propID == kpidPhySize)
    prop = _archiveSize;
  prop.Detach(value);
  return S_OK;
  COM_TRY_END
}

Z7_COM7F_IMF(CHandler::GetNumberOfItems(UInt32 *numItems))
{
  *numItems = static_cast<UInt32>(_items.size());
  return S_OK;
}

Z7_COM7F_IMF(CHandler::GetProperty(UInt32 index, PROPID propID, PROPVARIANT *value))
{
  COM_TRY_BEGIN
  if (index >= _items.size())
    return E_INVALIDARG;

  NCOM::CPropVariant prop;
  const CItem &item = _items[index];
  switch (propID)
  {
    case kpidPath: GetDisplayPath(item.Path, prop); break;
    case kpidIsDir: prop = item.IsDirectory; break;
    case kpidSize: if (!item.IsDirectory) prop = item.Size; break;
  }
  prop.Detach(value);
  return S_OK;
  COM_TRY_END
}

API_FUNC_static_IsArc IsArc_ZArchive(const Byte * /* p */, size_t size)
{
  // ZArchive has a footer signature at EOF, so extension-gated Open() is the
  // authoritative validation step.
  return size == 0 ? k_IsArc_Res_NEED_MORE : k_IsArc_Res_YES;
}
}

Z7_COM7F_IMF(CHandler::Open(
    IInStream *stream,
    const UInt64 * /* maxCheckStartPosition */,
    IArchiveOpenCallback * /* openCallback */))
{
  COM_TRY_BEGIN
  Close();
  if (!stream)
    return E_INVALIDARG;

  std::unique_ptr<CSevenZipIStream> streamAdapter(new CSevenZipIStream(stream));
  if (!streamAdapter->IsValid())
    return S_FALSE;
  _archiveSize = streamAdapter->GetSize();

  std::unique_ptr<std::istream> input(streamAdapter.release());
  std::unique_ptr<ZArchiveReader> reader(ZArchiveReader::OpenFromStream(std::move(input)));
  if (!reader)
  {
    Close();
    return S_FALSE;
  }

  _reader = std::move(reader);
  const HRESULT result = BuildItems();
  if (FAILED(result))
  {
    Close();
    return result;
  }
  return S_OK;
  COM_TRY_END
}

Z7_COM7F_IMF(CHandler::Close())
{
  _reader.reset();
  _items.clear();
  _archiveSize = 0;
  return S_OK;
}

Z7_COM7F_IMF(CHandler::Extract(
    const UInt32 *indices,
    UInt32 numItems,
    Int32 testMode,
    IArchiveExtractCallback *extractCallback))
{
  COM_TRY_BEGIN
  if (!extractCallback)
    return E_INVALIDARG;
  if (numItems == 0)
    return S_OK;

  const bool allFilesMode = numItems == (UInt32)(Int32)-1;
  const UInt32 itemCount = allFilesMode ? static_cast<UInt32>(_items.size()) : numItems;
  if (!allFilesMode && !indices)
    return E_INVALIDARG;

  UInt64 totalSize = 0;
  for (UInt32 i = 0; i < itemCount; i++)
  {
    const UInt32 index = allFilesMode ? i : indices[i];
    if (index >= _items.size())
      return E_INVALIDARG;
    const UInt64 size = _items[index].IsDirectory ? 0 : _items[index].Size;
    if (size > std::numeric_limits<UInt64>::max() - totalSize)
      return E_FAIL;
    totalSize += size;
  }
  RINOK(extractCallback->SetTotal(totalSize));

  const Int32 askMode = testMode ?
      NExtract::NAskMode::kTest : NExtract::NAskMode::kExtract;
  std::vector<Byte> buffer(_ZARCHIVE::COMPRESSED_BLOCK_SIZE);
  UInt64 completed = 0;

  for (UInt32 i = 0; i < itemCount; i++)
  {
    const UInt32 index = allFilesMode ? i : indices[i];
    const CItem &item = _items[index];
    CMyComPtr<ISequentialOutStream> output;
    RINOK(extractCallback->GetStream(index, &output, askMode));

    if (item.IsDirectory)
    {
      RINOK(extractCallback->PrepareOperation(askMode));
      RINOK(extractCallback->SetOperationResult(NExtract::NOperationResult::kOK));
      continue;
    }
    if (!testMode && !output)
      continue;

    RINOK(extractCallback->PrepareOperation(askMode));
    Int32 operationResult = NExtract::NOperationResult::kOK;
    const ZArchiveNodeHandle file = _reader->LookUp(item.Path, true, false);
    if (file == ZARCHIVE_INVALID_NODE)
      operationResult = NExtract::NOperationResult::kDataError;

    UInt64 offset = 0;
    while (operationResult == NExtract::NOperationResult::kOK && offset < item.Size)
    {
      const UInt32 request = static_cast<UInt32>(std::min<UInt64>(
          item.Size - offset, buffer.size()));
      const UInt64 read = _reader->ReadFromFile(file, offset, request, buffer.data());
      if (read == 0 || read > request)
      {
        operationResult = NExtract::NOperationResult::kDataError;
        break;
      }
      if (!testMode)
      {
        const HRESULT result = WriteStream(output, buffer.data(), static_cast<UInt32>(read));
        if (FAILED(result))
        {
          operationResult = NExtract::NOperationResult::kUnavailable;
          break;
        }
      }
      offset += read;
      completed += read;
      RINOK(extractCallback->SetCompleted(&completed));
    }
    if (offset != item.Size)
      operationResult = NExtract::NOperationResult::kDataError;
    RINOK(extractCallback->SetOperationResult(operationResult));
  }
  return S_OK;
  COM_TRY_END
}

Z7_COM7F_IMF(CHandler::UpdateItems(
    ISequentialOutStream *outStream,
    UInt32 numItems,
    IArchiveUpdateCallback *updateCallback))
{
  COM_TRY_BEGIN
  if (!outStream || !updateCallback)
    return E_INVALIDARG;
  if (_reader)
    return E_NOTIMPL;

  struct CUpdateItem
  {
    std::string Path;
    UInt64 Size = 0;
    bool IsDirectory = false;
    bool NewData = false;
  };

  std::vector<CUpdateItem> items;
  items.reserve(numItems);
  UInt64 totalSize = 0;
  for (UInt32 i = 0; i < numItems; i++)
  {
    Int32 newData = 0;
    Int32 newProps = 0;
    UInt32 indexInArchive = 0;
    RINOK(updateCallback->GetUpdateItemInfo(
        i, &newData, &newProps, &indexInArchive));
    if (!newData && indexInArchive != (UInt32)(Int32)-1)
      return E_NOTIMPL;

    CUpdateItem item;
    item.NewData = newData != 0;
    {
      NCOM::CPropVariant prop;
      RINOK(updateCallback->GetProperty(i, kpidIsDir, &prop));
      if (prop.vt == VT_EMPTY)
        item.IsDirectory = false;
      else if (prop.vt != VT_BOOL)
        return E_INVALIDARG;
      else
        item.IsDirectory = prop.boolVal != VARIANT_FALSE;
    }
    RINOK(GetUpdatePath(updateCallback, i, item.IsDirectory, item.Path));

    if (!item.IsDirectory)
    {
      NCOM::CPropVariant prop;
      RINOK(updateCallback->GetProperty(i, kpidSize, &prop));
      if (prop.vt != VT_UI8)
        return E_INVALIDARG;
      item.Size = prop.uhVal.QuadPart;
      if (item.Size > std::numeric_limits<UInt64>::max() - totalSize)
        return E_FAIL;
      totalSize += item.Size;
      if (!item.NewData)
        return E_NOTIMPL;
    }
    items.push_back(std::move(item));
    (void)newProps;
  }

  RINOK(updateCallback->SetTotal(totalSize));
  COutputContext outputContext;
  outputContext.Stream = outStream;
  CMyComPtr<ICompressProgressInfo> progress;
  updateCallback->QueryInterface(IID_ICompressProgressInfo, (void **)&progress);
  ZArchiveWriter writer(NewOutputFile, WriteOutputData, &outputContext);
  if (FAILED(outputContext.Result))
    return outputContext.Result;

  std::vector<Byte> buffer(_ZARCHIVE::COMPRESSED_BLOCK_SIZE);
  UInt64 completed = 0;
  for (UInt32 itemIndex = 0; itemIndex < items.size(); itemIndex++)
  {
    const CUpdateItem &item = items[itemIndex];
    if (item.IsDirectory)
    {
      if (!writer.MakeDir(item.Path.c_str(), true))
        return E_FAIL;
      continue;
    }

    const size_t separator = item.Path.find_last_of('/');
    if (separator != std::string::npos)
    {
      const std::string parent = item.Path.substr(0, separator);
      if (!writer.MakeDir(parent.c_str(), true))
        return E_FAIL;
    }
    if (!writer.StartNewFile(item.Path.c_str()))
      return E_FAIL;

    CMyComPtr<ISequentialInStream> input;
    RINOK(updateCallback->GetStream(itemIndex, &input));
    if (!input)
      return E_FAIL;

    UInt64 readSize = 0;
    while (readSize < item.Size)
    {
      const UInt32 request = static_cast<UInt32>(std::min<UInt64>(
          item.Size - readSize, buffer.size()));
      UInt32 processed = 0;
      RINOK(input->Read(buffer.data(), request, &processed));
      if (processed == 0 || processed > request)
        return E_FAIL;
      writer.AppendData(buffer.data(), processed);
      readSize += processed;
      completed += processed;
      RINOK(updateCallback->SetCompleted(&completed));
      if (progress)
        RINOK(progress->SetRatioInfo(&completed, &outputContext.BytesWritten));
      if (writer.HasError() || FAILED(outputContext.Result))
        return FAILED(outputContext.Result) ? outputContext.Result : E_FAIL;
    }
    if (readSize != item.Size)
      return E_FAIL;
  }

  writer.Finalize();
  if (writer.HasError() || FAILED(outputContext.Result))
    return FAILED(outputContext.Result) ? outputContext.Result : E_FAIL;
  if (progress)
    RINOK(progress->SetRatioInfo(&completed, &outputContext.BytesWritten));
  return updateCallback->SetOperationResult(NUpdate::NOperationResult::kOK);
  COM_TRY_END
}

Z7_COM7F_IMF(CHandler::GetFileTimeType(UInt32 *type))
{
  *type = GET_FileTimeType_NotDefined_for_GetFileTimeType;
  return S_OK;
}

IMP_CreateArcIn
IMP_CreateArcOut
REGISTER_ARC_R(
  "zarchive", "zar wua", NULL, 0x20,
  0, NULL,
  0,
  NArcInfoFlags::kBackwardOpen |
      NArcInfoFlags::kByExtOnlyOpen,
  0,
  CreateArc, CreateArcOut,
  IsArc_ZArchive)

}}
