import { Wifi } from 'lucide-react';
import type { NavTabId } from '../utils/dashboardLogic';

interface TopNavigationProps {
  activeTab: NavTabId;
  onSelectTab: (tab: NavTabId) => void;
  onOpenHome: () => void;
  onOpenNetworkModal: () => void;
  onOpenArchModal: () => void;
}

const NAV_ITEMS: readonly [NavTabId, string][] = [
  ['home', 'Home'], ['library', 'Library'], ['mods', 'Mods'], ['tools', 'Tools'], ['settings', 'Settings'],
];

export function TopNavigation({ activeTab, onSelectTab, onOpenHome, onOpenNetworkModal, onOpenArchModal }: TopNavigationProps) {
  return (
    <header className="app-bar">
      <div className="app-bar-inner">
        <button type="button" className="wordmark" onClick={onOpenHome} aria-label="Tiramisu home">
          <span className="brand-mark" aria-hidden="true"><i /><i /><i /></span>
          Tiramisu
        </button>
        <nav className="app-nav" aria-label="Dashboard primary navigation">
          {NAV_ITEMS.map(([id, label]) => (
            <button type="button" key={id} aria-current={activeTab === id ? 'page' : undefined}
              onClick={() => onSelectTab(id)}>{label}</button>
          ))}
        </nav>
        <div className="app-bar-tools">
          <button type="button" className="icon-action" onClick={onOpenNetworkModal} aria-label="Network settings">
            <Wifi size={19} />
          </button>
          <button type="button" className="icon-action" onClick={onOpenArchModal} aria-label="Console details">
            <img className="status-logo" src="/assets/tiramisu/avatar_bear.png" alt="" />
          </button>
        </div>
      </div>
    </header>
  );
}
