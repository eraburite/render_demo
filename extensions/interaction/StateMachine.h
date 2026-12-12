#pragma once

// 通用状态机（状态模式）。
//
// 设计约束：
//   * 状态对象不拥有上下文，也不作为上下文的成员保存；StateMachine 只保存
//     当前 IState 指针。状态对象通常是函数内静态对象，因此上下文（Game）
//     仍可按值复制，自测里 return by value 不会留下悬空指针；
//   * 上下文与输入类型都是模板参数，breakout 用自己的 Input 结构，交互层
//     可以继续用 InputSnapshot；
//   * transition() 在状态内调用是安全的：先 onExit(旧)，再 onEnter(新)；
//     同一状态重复 transition 不触发回调。
template <typename ContextT, typename InputT>
class IState {
public:
    virtual ~IState() = default;
    virtual void onEnter(ContextT &) {}
    virtual void onUpdate(ContextT &, float, const InputT &) {}
    virtual void onExit(ContextT &) {}
};

template <typename ContextT, typename InputT>
class StateMachine {
public:
    void transition(ContextT &context, IState<ContextT, InputT> *next)
    {
        if (next == m_current) {
            return;
        }
        if (m_current != nullptr) {
            m_current->onExit(context);
        }
        m_current = next;
        if (m_current != nullptr) {
            m_current->onEnter(context);
        }
    }

    void update(ContextT &context, float deltaTime, const InputT &input)
    {
        if (m_current != nullptr) {
            m_current->onUpdate(context, deltaTime, input);
        }
    }

    IState<ContextT, InputT> *current() const { return m_current; }

private:
    IState<ContextT, InputT> *m_current = nullptr;
};
