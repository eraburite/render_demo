#pragma once

#include <glm/glm.hpp>

// 第一人称相机模型：维护位置、欧拉角（yaw/pitch）、移动速度与视域，并保证
// Front/Right/Up 始终由 yaw/pitch 派生、Pitch 与 FOV 始终落在合法区间。
//
// 职责边界：
//   * 本类只提供“相机语义”操作（移动、旋转、缩放），不解释键盘/鼠标/滚轮；
//   * FirstPersonCameraController 负责把输入动作与灵敏度映射到这些操作；
//   * 角度单位统一为度，局部坐标约定 x=右、y=上、z=前。
class Camera {
public:
    // 默认值与约束集中在此，避免匿名命名空间常量污染全局作用域。
    static constexpr float kDefaultYawDegrees = -90.0f;
    static constexpr float kDefaultPitchDegrees = 0.0f;
    static constexpr float kDefaultMovementSpeed = 2.5f;
    static constexpr float kDefaultFovDegrees = 45.0f;
    static constexpr float kMinFovDegrees = 1.0f;
    static constexpr float kMaxFovDegrees = 45.0f;
    static constexpr float kMaxAbsPitchDegrees = 89.0f;

    // 构造参数集中管理；后续新增相机属性时提供默认值即可保持旧调用点不变。
    struct Config {
        glm::vec3 position{0.0f};
        glm::vec3 worldUp{0.0f, 1.0f, 0.0f};
        float yawDegrees = kDefaultYawDegrees;
        float pitchDegrees = kDefaultPitchDegrees;
        float movementSpeed = kDefaultMovementSpeed;
        float fovDegrees = kDefaultFovDegrees;
    };

    Camera();
    explicit Camera(const Config &config);
    // 兼容既有调用：位置 + 世界上方向 + 初始 yaw/pitch。
    Camera(glm::vec3 position, glm::vec3 worldUp = glm::vec3(0.0f, 1.0f, 0.0f),
           float yawDegrees = kDefaultYawDegrees, float pitchDegrees = kDefaultPitchDegrees);

    // ---- 只读状态 ----
    const glm::vec3 &position() const { return m_position; }
    const glm::vec3 &worldUp() const { return m_worldUp; }
    const glm::vec3 &front() const { return m_front; }
    const glm::vec3 &right() const { return m_right; }
    const glm::vec3 &up() const { return m_up; }

    float yawDegrees() const { return m_yawDegrees; }
    float pitchDegrees() const { return m_pitchDegrees; }
    float movementSpeed() const { return m_movementSpeed; }
    float fovDegrees() const { return m_fovDegrees; }

    // 由位置与派生基向量构造视图矩阵。
    glm::mat4 viewMatrix() const;

    // ---- 受约束的状态修改 ----
    void setPosition(const glm::vec3 &position) { m_position = position; }
    void setMovementSpeed(float speed);
    // worldUp 会被归一化；零向量回退为 (0,1,0)。
    void setWorldUp(const glm::vec3 &worldUp);
    // pitch 会被钳制到 [-89, 89]，并同步重建 Front/Right/Up。
    void setYawPitchDegrees(float yawDegrees, float pitchDegrees);
    void rotateBy(float deltaYawDegrees, float deltaPitchDegrees);
    // localDelta 为相机局部坐标：x=右、y=上、z=前。
    void moveLocal(const glm::vec3 &localDelta);
    // 视域角会被钳制到 [1, 45] 度；角度越小画面越“近”。
    void setFovDegrees(float fovDegrees);
    void adjustFovBy(float deltaDegrees);

private:
    void rebuildBasis();

    glm::vec3 m_position{0.0f};
    glm::vec3 m_worldUp{0.0f, 1.0f, 0.0f};
    glm::vec3 m_front{0.0f, 0.0f, -1.0f};
    glm::vec3 m_right{1.0f, 0.0f, 0.0f};
    glm::vec3 m_up{0.0f, 1.0f, 0.0f};

    float m_yawDegrees = kDefaultYawDegrees;
    float m_pitchDegrees = kDefaultPitchDegrees;
    float m_movementSpeed = kDefaultMovementSpeed;
    float m_fovDegrees = kDefaultFovDegrees;
};
