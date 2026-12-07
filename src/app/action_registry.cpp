#include "app/action_registry.h"

namespace mypin {

ActionRegistry::ActionRegistry(QObject* parent)
    : QObject(parent)
{
}

void ActionRegistry::add(const Action& action)
{
    for (Action& existing : m_actions) {
        if (existing.id == action.id) {
            existing = action;
            return;
        }
    }
    m_actions.append(action);
}

bool ActionRegistry::contains(const QString& id) const
{
    for (const Action& action : m_actions) {
        if (action.id == id)
            return true;
    }
    return false;
}

bool ActionRegistry::trigger(const QString& id)
{
    for (const Action& action : m_actions) {
        if (action.id == id) {
            if (action.handler)
                action.handler();
            emit triggered(id);
            return true;
        }
    }
    return false;
}

Action ActionRegistry::action(const QString& id) const
{
    for (const Action& action : m_actions) {
        if (action.id == id)
            return action;
    }
    return Action();
}

} // namespace mypin
