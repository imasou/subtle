#pragma once
// Vulkan backend. Games use engine.h and never include this file.
#include <glm/glm.hpp>
#include <vk_mem_alloc.h>

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

struct SDL_Window;

struct Vertex {
    glm::vec3 position, normal;
    glm::vec2 uv;
    glm::u8vec4 joints{0}, weights{0}; // weights add up to 255, only used when drawn with bones
};

struct Sprite {
    glm::vec2 position, size;
    glm::vec4 uv, color;
    uint32_t texture;
    float rotation;
};

struct Globals {
    glm::mat4 viewProj;
    glm::vec3 sunDirection;
    float ambient;
    glm::vec2 screen; // filled in by the renderer
};

struct MeshDraw {
    glm::mat4 transform;
    glm::vec4 color;
    uint32_t mesh, texture;
    uint32_t firstBone = UINT32_MAX; // in the bones given to draw. The default is a mesh that does not bend
};

class Renderer {
public:
    explicit Renderer(SDL_Window* window);
    ~Renderer();
    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    // shortcut: meshes and textures live until shutdown, add unloading when levels outgrow VRAM
    uint32_t createMesh(std::span<const Vertex> vertices, std::span<const uint32_t> indices);
    uint32_t createTexture(const void* rgba, uint32_t width, uint32_t height, bool pixelated);

    // Returns false if the frame was skipped (minimized window, or swapchain being rebuilt).
    bool draw(Globals globals, glm::vec3 background, std::span<const MeshDraw> meshes,
              std::span<const glm::mat4> bones, std::span<const Sprite> sprites, const std::string& screenshotPath);

private:
    struct Buffer {
        VkBuffer handle{};
        VmaAllocation allocation{};
        void* mapped{};
        VkDeviceAddress address{};
        VkDeviceSize size{};
    };
    struct Image {
        VkImage handle{};
        VmaAllocation allocation{};
        VkImageView view{};
    };
    struct Mesh {
        Buffer vertices, indices;
        uint32_t indexCount;
    };
    struct Frame {
        VkCommandPool pool{};
        VkCommandBuffer cmd{};
        VkSemaphore acquired{};
        VkFence done{};
        Buffer data; // Globals, then sprites, then bones
    };

    void createDevice();
    void createDescriptors();
    bool createSwapchain(int width, int height);
    void destroySwapchainViews();
    VkPipeline createPipeline(std::span<const uint32_t> vert, std::span<const uint32_t> frag, bool isSprite);
    Buffer createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VmaAllocationCreateFlags flags);
    Buffer uploadBuffer(const void* data, VkDeviceSize size, VkBufferUsageFlags usage);
    void destroyBuffer(Buffer& buffer);
    Image createImage(VkFormat format, uint32_t width, uint32_t height, uint32_t mips, VkImageUsageFlags usage,
                      VkImageAspectFlags aspect);
    void destroyImage(Image& image);
    template <class F> void submitNow(F&& record);
    void saveScreenshot(Buffer& pixels, const std::string& path);

    SDL_Window* window;
    VkInstance instance{};
    VkSurfaceKHR surface{};
    VkPhysicalDevice gpu{};
    VkDevice device{};
    uint32_t queueFamily{};
    VkQueue queue{};
    VmaAllocator allocator{};

    VkSwapchainKHR swapchain{};
    VkSurfaceFormatKHR surfaceFormat{};
    VkExtent2D extent{};
    glm::ivec2 requestedSize{0};
    bool canScreenshot = false;
    std::vector<VkImage> swapImages;
    std::vector<VkImageView> swapViews;
    std::vector<VkSemaphore> rendered; // one per swapchain image
    Image depth;

    VkDescriptorSetLayout setLayout{};
    VkDescriptorPool descriptorPool{};
    VkDescriptorSet textureSet{};
    VkPipelineLayout pipelineLayout{};
    VkPipeline meshPipeline{}, spritePipeline{};
    VkSampler smoothSampler{}, pixelSampler{};

    VkCommandPool uploadPool{};
    std::array<Frame, 2> frames;
    uint32_t frameIndex = 0;
    std::vector<Mesh> meshes;
    std::vector<Image> textures;
};
