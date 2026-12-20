// Portable PE32 image reader used by the embedded legacy OSM runtime.

#include <osm_emu/osm32img.h>
#include <osm_emu/osm32cpu.h>

#include <algorithm>
#include <cstdio>
#include <limits>
#include <sstream>
#include <cstring>

namespace
{

// Grows *data to the first size bytes of the file.
bool ReadMore(FILE *file, std::vector<uint8_t> *data, uint32_t size,
              uint32_t fileLength)
{
   const size_t have = data->size();
   if (size <= have)
      return true;
   if (size > fileLength || size > 0x100000)
      return false;
   data->resize(size);
   return fseek(file, static_cast<long>(have), SEEK_SET) == 0 &&
          fread(&(*data)[have], 1, size - have, file) == size - have;
}

struct cFileCloser
{
   explicit cFileCloser(FILE *file) : m_file(file) {}
   ~cFileCloser() { fclose(m_file); }
   FILE *m_file;
};

uint16_t Read16(const uint8_t *p)
{
   return static_cast<uint16_t>(p[0] | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t Read32(const uint8_t *p)
{
   return static_cast<uint32_t>(p[0]) |
          (static_cast<uint32_t>(p[1]) << 8) |
          (static_cast<uint32_t>(p[2]) << 16) |
          (static_cast<uint32_t>(p[3]) << 24);
}

void Write32(uint8_t *p, uint32_t value)
{
   p[0] = static_cast<uint8_t>(value);
   p[1] = static_cast<uint8_t>(value >> 8);
   p[2] = static_cast<uint8_t>(value >> 16);
   p[3] = static_cast<uint8_t>(value >> 24);
}

bool Fail(std::string *error, const char *message)
{
   if (error)
      *error = message;
   return false;
}

bool FailAt(std::string *error, const char *message, uint32_t value)
{
   if (error)
   {
      std::ostringstream text;
      text << message << " 0x" << std::hex << value;
      *error = text.str();
   }
   return false;
}

} // namespace

namespace osm32
{

cImage::cImage()
 : m_memory(0),
   m_imageSize(0),
   m_preferredBase(0),
   m_loadedBase(0),
   m_entryPointRva(0)
{
}

bool cImage::Contains(uint32_t rva, size_t size) const
{
   return rva <= m_imageSize && size <= m_imageSize - rva;
}

bool cImage::Copy(uint32_t rva, void *destination, size_t size) const
{
   if (!Contains(rva, size))
      return false;
   if (!m_memory)
   {
      if (size)
         memcpy(destination, &m_image[rva], size);
      return true;
   }
   uint8_t *out = static_cast<uint8_t *>(destination);
   for (size_t i = 0; i < size; ++i)
      if (!m_memory->Read8(m_loadedBase + rva + static_cast<uint32_t>(i),
                           &out[i], 0))
         return false;
   return true;
}

uint32_t cImage::Get32(uint32_t rva) const
{
   uint8_t bytes[4] = { 0, 0, 0, 0 };
   Copy(rva, bytes, 4);
   return Read32(bytes);
}

uint16_t cImage::Get16(uint32_t rva) const
{
   uint8_t bytes[2] = { 0, 0 };
   Copy(rva, bytes, 2);
   return Read16(bytes);
}

bool cImage::StringAt(uint32_t rva, std::string *text) const
{
   text->clear();
   for (uint32_t at = rva; at < m_imageSize; ++at)
   {
      char c;
      if (!Copy(at, &c, 1))
         return false;
      if (!c)
         return true;
      text->push_back(c);
   }
   return false;
}

bool cImage::Patch32(uint32_t rva, uint32_t value, std::string *error)
{
   if (!Contains(rva, 4))
      return Fail(error, "OSM patch lies outside the image");
   if (m_memory)
      return m_memory->Write32(m_loadedBase + rva, value, error);
   Write32(&m_image[rva], value);
   return true;
}

bool cImage::Load(const char *path, std::string *error)
{
   return Load(path, 0, error);
}

bool cImage::Load(const char *path, cMemory *memory, std::string *error)
{
   std::vector<uint8_t>().swap(m_image);
   m_memory = 0;
   m_imageSize = 0;
   m_imports.clear();
   m_exports.clear();
   m_relocations.clear();
   m_preferredBase = 0;
   m_loadedBase = 0;
   m_entryPointRva = 0;

   FILE *file = fopen(path, "rb");
   if (!file)
      return Fail(error, "cannot open OSM image");
   cFileCloser closer(file);
   if (fseek(file, 0, SEEK_END) != 0)
      return Fail(error, "cannot read OSM image");
   const long length = ftell(file);
   if (length < 0x40)
      return Fail(error, "OSM is not an MZ executable");
   const uint32_t fileLength = static_cast<uint32_t>(length);

   // Only the headers are read whole; sections follow piece by piece.
   std::vector<uint8_t> head;
   if (!ReadMore(file, &head, (std::min)(fileLength, static_cast<uint32_t>(0x1000)), fileLength))
      return Fail(error, "cannot read OSM image");
   if (Read16(&head[0]) != 0x5a4d)
      return Fail(error, "OSM is not an MZ executable");
   const uint32_t peOffset = Read32(&head[0x3c]);
   if (peOffset > fileLength - 24 ||
       !ReadMore(file, &head, peOffset + 24, fileLength) ||
       Read32(&head[peOffset]) != 0x00004550)
      return Fail(error, "OSM has no valid PE header");

   const uint32_t coff = peOffset + 4;
   const uint16_t machine = Read16(&head[coff]);
   const uint16_t sectionCount = Read16(&head[coff + 2]);
   const uint16_t optionalSize = Read16(&head[coff + 16]);
   if (machine != 0x014c)
      return FailAt(error, "OSM is not an x86 image; machine is", machine);
   if (!sectionCount || sectionCount > 96)
      return Fail(error, "OSM has an invalid section count");

   const uint32_t optional = peOffset + 24;
   if (optionalSize < 96 ||
       !ReadMore(file, &head, optional + optionalSize, fileLength))
      return Fail(error, "OSM has a truncated PE32 optional header");
   const uint32_t sectionOffset = optional + optionalSize;
   if (!ReadMore(file, &head, sectionOffset + sectionCount * 40u, fileLength))
      return Fail(error, "OSM has a truncated section table");
   if (Read16(&head[optional]) != 0x010b)
      return Fail(error, "OSM is not a PE32 image");

   m_entryPointRva = Read32(&head[optional + 16]);
   m_preferredBase = Read32(&head[optional + 28]);
   m_loadedBase = m_preferredBase;
   const uint32_t imageSize = Read32(&head[optional + 56]);
   const uint32_t headerSize = Read32(&head[optional + 60]);
   if (!imageSize || imageSize > 0x40000000)
      return Fail(error, "OSM has an invalid image size");
   if (m_entryPointRva >= imageSize)
      return Fail(error, "OSM entry point lies outside the image");

   const uint32_t directoryCount = Read32(&head[optional + 92]);
   const uint32_t availableDirectories = optionalSize > 96
      ? static_cast<uint32_t>((optionalSize - 96) / 8) : 0;
   const uint32_t usableDirectories = (std::min)(directoryCount, availableDirectories);
   uint32_t exportRva = 0, exportSize = 0;
   uint32_t importRva = 0, importSize = 0;
   uint32_t relocRva = 0, relocSize = 0;
   if (usableDirectories > 0)
   {
      exportRva = Read32(&head[optional + 96]);
      exportSize = Read32(&head[optional + 100]);
   }
   if (usableDirectories > 1)
   {
      importRva = Read32(&head[optional + 104]);
      importSize = Read32(&head[optional + 108]);
   }
   if (usableDirectories > 5)
   {
      relocRva = Read32(&head[optional + 136]);
      relocSize = Read32(&head[optional + 140]);
   }

   const uint32_t headersToCopy = (std::min)(
      (std::min)(headerSize, fileLength), imageSize);
   if (!ReadMore(file, &head, headersToCopy, fileLength))
      return Fail(error, "cannot read OSM image");

   if (memory)
   {
      if (!memory->Map(m_preferredBase, imageSize,
                       kMemRead | kMemWrite | kMemExecute, error))
         return false;
      m_memory = memory;
      m_imageSize = imageSize;
      if (headersToCopy &&
          !memory->Load(m_loadedBase, &head[0], headersToCopy, error))
         return false;
   }
   else
   {
      try
      {
         m_image.assign(imageSize, 0);
      }
      catch (...)
      {
         return Fail(error, "cannot allocate the OSM guest image");
      }
      m_imageSize = imageSize;
      if (headersToCopy)
         memcpy(&m_image[0], &head[0], headersToCopy);
   }

   for (uint16_t i = 0; i < sectionCount; ++i)
   {
      const uint8_t *section = &head[sectionOffset + i * 40u];
      const uint32_t virtualAddress = Read32(section + 12);
      const uint32_t rawSize = Read32(section + 16);
      const uint32_t rawOffset = Read32(section + 20);
      if (!rawSize)
         continue;
      if (rawOffset > fileLength || rawSize > fileLength - rawOffset ||
          virtualAddress > imageSize || rawSize > imageSize - virtualAddress)
         return Fail(error, "OSM section lies outside its file or image");
      if (fseek(file, static_cast<long>(rawOffset), SEEK_SET) != 0)
         return Fail(error, "cannot read OSM image");
      uint8_t buffer[4096];
      for (uint32_t done = 0; done < rawSize; )
      {
         const uint32_t chunk = (std::min)(rawSize - done,
                                           static_cast<uint32_t>(sizeof(buffer)));
         uint8_t *target = m_memory ? buffer : &m_image[virtualAddress + done];
         if (fread(target, 1, chunk, file) != chunk)
            return Fail(error, "cannot read OSM image");
         if (m_memory &&
             !m_memory->Load(m_loadedBase + virtualAddress + done, buffer,
                             chunk, error))
            return false;
         done += chunk;
      }
   }
   std::vector<uint8_t>().swap(head);

   if (exportRva && !ReadExports(exportRva, exportSize, error))
      return false;
   if (importRva && !ReadImports(importRva, importSize, error))
      return false;
   // A mapped image stays at its preferred base: no relocations needed.
   if (!m_memory && relocRva && !ReadRelocations(relocRva, relocSize, error))
      return false;
   if (error)
      error->clear();
   return true;
}

bool cImage::ReadExports(uint32_t rva, uint32_t size, std::string *error)
{
   if (!Contains(rva, 40) || (size && !Contains(rva, size)))
      return Fail(error, "OSM export directory lies outside the image");
   const uint32_t functionCount = Get32(rva + 20);
   const uint32_t nameCount = Get32(rva + 24);
   const uint32_t functionRvas = Get32(rva + 28);
   const uint32_t nameRvas = Get32(rva + 32);
   const uint32_t ordinals = Get32(rva + 36);
   if (functionCount > 0x100000 || nameCount > 0x100000 ||
       !Contains(functionRvas, static_cast<size_t>(functionCount) * 4) ||
       !Contains(nameRvas, static_cast<size_t>(nameCount) * 4) ||
       !Contains(ordinals, static_cast<size_t>(nameCount) * 2))
      return Fail(error, "OSM export tables are invalid");
   for (uint32_t i = 0; i < nameCount; ++i)
   {
      const uint32_t nameRva = Get32(nameRvas + i * 4);
      const uint16_t ordinal = Get16(ordinals + i * 2);
      sExport item;
      if (!StringAt(nameRva, &item.name) || ordinal >= functionCount)
         return Fail(error, "OSM contains an invalid named export");
      item.rva = Get32(functionRvas + ordinal * 4);
      if (!Contains(item.rva, 1))
         return Fail(error, "OSM export target lies outside the image");
      m_exports.push_back(item);
   }
   return true;
}

bool cImage::ReadImports(uint32_t rva, uint32_t size, std::string *error)
{
   if (!Contains(rva, 20) || (size && !Contains(rva, size)))
      return Fail(error, "OSM import directory lies outside the image");
   const uint32_t maxDescriptors = size ? size / 20 : 0x10000;
   bool terminated = false;
   for (uint32_t descriptorIndex = 0;
        descriptorIndex < maxDescriptors; ++descriptorIndex)
   {
      const uint32_t descriptorRva = rva + descriptorIndex * 20;
      if (!Contains(descriptorRva, 20))
         return Fail(error, "OSM import descriptor lies outside the image");
      const uint32_t lookupRva = Get32(descriptorRva);
      const uint32_t moduleRva = Get32(descriptorRva + 12);
      const uint32_t iatRva = Get32(descriptorRva + 16);
      if (!lookupRva && !moduleRva && !iatRva)
      {
         terminated = true;
         break;
      }
      std::string module;
      const uint32_t thunkRva = lookupRva ? lookupRva : iatRva;
      if (!StringAt(moduleRva, &module) || !thunkRva || !iatRva)
         return Fail(error, "OSM contains an invalid import descriptor");
      bool thunkTerminated = false;
      for (uint32_t thunkIndex = 0; thunkIndex < 0x100000; ++thunkIndex)
      {
         const uint32_t lookupEntry = thunkRva + thunkIndex * 4;
         const uint32_t iatEntry = iatRva + thunkIndex * 4;
         if (!Contains(lookupEntry, 4) || !Contains(iatEntry, 4))
            return Fail(error, "OSM import thunk lies outside the image");
         const uint32_t value = Get32(lookupEntry);
         if (!value)
         {
            thunkTerminated = true;
            break;
         }
         sImport item;
         item.module = module;
         item.iatRva = iatEntry;
         item.byOrdinal = (value & 0x80000000u) != 0;
         item.ordinal = static_cast<uint16_t>(value);
         if (!item.byOrdinal)
         {
            if (!Contains(value, 3))
               return Fail(error, "OSM import name lies outside the image");
            if (!StringAt(value + 2, &item.name))
               return Fail(error, "OSM contains an unterminated import name");
         }
         m_imports.push_back(item);
      }
      if (!thunkTerminated)
         return Fail(error, "OSM import thunk table is not terminated");
   }
   if (!terminated)
      return Fail(error, "OSM import directory is not terminated");
   return true;
}

bool cImage::ReadRelocations(uint32_t rva, uint32_t size, std::string *error)
{
   if (!size || !Contains(rva, size))
      return Fail(error, "OSM relocation directory lies outside the image");

   uint32_t offset = 0;
   while (offset < size)
   {
      if (size - offset < 8)
         return Fail(error, "OSM has a truncated relocation block");
      const uint32_t pageRva = Read32(&m_image[rva + offset]);
      const uint32_t blockSize = Read32(&m_image[rva + offset + 4]);
      if (blockSize < 8 || blockSize > size - offset || (blockSize & 1))
         return Fail(error, "OSM has an invalid relocation block");

      const uint32_t entryCount = (blockSize - 8) / 2;
      for (uint32_t i = 0; i < entryCount; ++i)
      {
         const uint16_t entry = Read16(&m_image[rva + offset + 8 + i * 2]);
         const uint16_t type = entry >> 12;
         if (type == 0)
            continue;
         if (type != 3)
            return FailAt(error, "OSM uses unsupported PE32 relocation type", type);
         const uint32_t fixupRva = pageRva + (entry & 0x0fff);
         if (!Contains(fixupRva, 4))
            return Fail(error, "OSM relocation target lies outside the image");
         sRelocation relocation;
         relocation.rva = fixupRva;
         m_relocations.push_back(relocation);
      }
      offset += blockSize;
   }
   return true;
}

bool cImage::Relocate(uint32_t newBase, std::string *error)
{
   const uint32_t delta = newBase - m_loadedBase;
   if (!delta)
      return true;
   if (m_memory)
      return Fail(error, "an OSM mapped into guest memory cannot be moved");
   if (m_relocations.empty())
      return Fail(error, "OSM cannot be moved because it has no relocations");

   for (size_t i = 0; i < m_relocations.size(); ++i)
   {
      uint8_t *target = &m_image[m_relocations[i].rva];
      Write32(target, Read32(target) + delta);
   }
   m_loadedBase = newBase;
   if (error)
      error->clear();
   return true;
}

uint32_t cImage::FindExport(const char *name) const
{
   for (size_t i = 0; i < m_exports.size(); ++i)
      if (m_exports[i].name == name)
         return m_loadedBase + m_exports[i].rva;
   return 0;
}

} // namespace osm32
