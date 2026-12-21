using System.Collections.Generic;

namespace Ryujinx.Graphics.Shader.StructuredIr
{
    class ShaderProperties
    {
        private readonly Dictionary<int, BufferDefinition> _constantBuffers;
        private readonly Dictionary<int, BufferDefinition> _storageBuffers;
        private readonly Dictionary<SetBindingPair, TextureDefinition> _textures;
        private readonly Dictionary<SetBindingPair, TextureDefinition> _images;
        private readonly Dictionary<int, MemoryDefinition> _localMemories;
        private readonly Dictionary<int, MemoryDefinition> _sharedMemories;

        public IReadOnlyDictionary<int, BufferDefinition> ConstantBuffers => _constantBuffers;
        public IReadOnlyDictionary<int, BufferDefinition> StorageBuffers => _storageBuffers;
        public IReadOnlyDictionary<SetBindingPair, TextureDefinition> Textures => _textures;
        public IReadOnlyDictionary<SetBindingPair, TextureDefinition> Images => _images;
        public IReadOnlyDictionary<int, MemoryDefinition> LocalMemories => _localMemories;
        public IReadOnlyDictionary<int, MemoryDefinition> SharedMemories => _sharedMemories;

        // Reference port: a global memory access traced to no storage buffer goes through a physical storage buffer pointer (GlobalToStorage.TryGenerateRawStorageOp)
        public bool UsesPhysicalPointers { get; set; }

        // S2A：片元着色器只因整池已读标记（S2APoolReadMark）才有写：标记写不该改游戏原来的测试时机，按提前做片元测试出（TranslatorContext.Generate 判）
        public bool S2APoolMarkEarlyTests { get; set; }

        public ShaderProperties()
        {
            _constantBuffers = new Dictionary<int, BufferDefinition>();
            _storageBuffers = new Dictionary<int, BufferDefinition>();
            _textures = new Dictionary<SetBindingPair, TextureDefinition>();
            _images = new Dictionary<SetBindingPair, TextureDefinition>();
            _localMemories = new Dictionary<int, MemoryDefinition>();
            _sharedMemories = new Dictionary<int, MemoryDefinition>();
        }

        public void AddOrUpdateConstantBuffer(BufferDefinition definition)
        {
            _constantBuffers[definition.Binding] = definition;
        }

        public void AddOrUpdateStorageBuffer(BufferDefinition definition)
        {
            if (_storageBuffers.TryGetValue(definition.Binding, out BufferDefinition previous))
            {
                definition = definition.WithFlags(definition.Flags | previous.Flags);
            }
            _storageBuffers[definition.Binding] = definition;
        }

        public void SetStorageBufferWritten(int binding)
        {
            BufferDefinition definition = _storageBuffers[binding];
            _storageBuffers[binding] = definition.WithFlags(definition.Flags | BufferUsageFlags.Write);
        }

        // S2A：顶点存储拆分的去写版删掉了对这个绑定的全部写之后，撤回「写过」，SPIR-V 照常按只读打 NonWritable
        public void S2AClearStorageBufferWritten(int binding)
        {
            BufferDefinition definition = _storageBuffers[binding];
            _storageBuffers[binding] = definition.WithFlags(definition.Flags & ~BufferUsageFlags.Write);
        }

        public void AddOrUpdateTexture(TextureDefinition definition)
        {
            _textures[new(definition.Set, definition.Binding)] = definition;
        }

        public void AddOrUpdateImage(TextureDefinition definition)
        {
            _images[new(definition.Set, definition.Binding)] = definition;
        }

        public int AddLocalMemory(MemoryDefinition definition)
        {
            int id = _localMemories.Count;
            _localMemories.Add(id, definition);

            return id;
        }

        public int AddSharedMemory(MemoryDefinition definition)
        {
            int id = _sharedMemories.Count;
            _sharedMemories.Add(id, definition);

            return id;
        }

        public static TextureFormat GetTextureFormat(IGpuAccessor gpuAccessor, int handle, int cbufSlot = -1, bool isTexelBuffer = false)
        {
            // When the formatted load extension is supported, we don't need to
            // specify a format, we can just declare it without a format and the GPU will handle it.
            // Texel buffer 除外：Sampled Type 与操作数类型必须与绑定视图数值型一致（VUID-07753），
            // 只有拿到描述符格式才知道该用 uint / sint / float，所以总是查询。
            // 注意：本函数返回的是视图格式（进 TextureInfo / texOp.Format）；OpTypeImage 的
            // Image Format 声明由 ResourceManager 按宿主无格式读写能力再判（VUID-08737）。
            if (gpuAccessor.QueryHostSupportsImageLoadFormatted() && !isTexelBuffer)
            {
                // S2A：宿主能无格式读写时默认仍声明 Unknown；BGRA8 家族必须让宿主按 RGBA8 视图＋R/B 互换访问，
                //   由 QueryS2AStorageImageFormat 点名（其它格式仍答 Unknown，行为不变）。
                return gpuAccessor.QueryS2AStorageImageFormat(handle, cbufSlot);
            }

            TextureFormat format = gpuAccessor.QueryTextureFormat(handle, cbufSlot);

            if (format == TextureFormat.Unknown)
            {
                gpuAccessor.Log($"Unknown format for texture {handle}.");

                format = TextureFormat.R8G8B8A8Unorm;
            }

            return format;
        }

        private static bool FormatSupportsAtomic(TextureFormat format)
        {
            return format is TextureFormat.R32Sint or TextureFormat.R32Uint;
        }

        public static TextureFormat GetTextureFormatAtomic(IGpuAccessor gpuAccessor, int handle, int cbufSlot = -1)
        {
            // Atomic image instructions do not support GL_EXT_shader_image_load_formatted,
            // and must have a type specified. Default to R32Sint if not available.

            TextureFormat format = gpuAccessor.QueryTextureFormat(handle, cbufSlot);

            if (!FormatSupportsAtomic(format))
            {
                gpuAccessor.Log($"Unsupported format for texture {handle}: {format}.");

                format = TextureFormat.R32Sint;
            }

            return format;
        }
    }
}
