import { useEffect, useRef, useState, type ReactNode } from 'react';
import { Maximize2, Minimize2, X } from 'lucide-react';

interface TiramisuWindowProps {
  title: string;
  subtitle?: string;
  systemPath?: string;
  onClose: () => void;
  maxWidthClass?: string;
  headerRight?: ReactNode;
  children: ReactNode;
}

export function TiramisuWindow({
  title, subtitle, systemPath, onClose, maxWidthClass = 'max-w-4xl', headerRight, children,
}: TiramisuWindowProps) {
  const dialog = useRef<HTMLDialogElement>(null);
  const [maximized, setMaximized] = useState(false);

  useEffect(() => {
    const node = dialog.current;
    if (!node) return;
    const previous = document.activeElement;
    node.showModal();
    return () => {
      node.close();
      if (previous instanceof HTMLElement && previous.isConnected) previous.focus();
    };
  }, []);

  return (
    <dialog ref={dialog} aria-label={title} className={`workspace-window ${maximized ? 'workspace-window--full' : maxWidthClass}`}
      onCancel={(event) => { event.preventDefault(); onClose(); }}>
      <header className="workspace-window-header">
        <div className="min-w-0">
          <h2>{title}</h2>
          {subtitle && <p>{subtitle}</p>}
          {systemPath && <p className="workspace-window-path" title={systemPath}>{systemPath}</p>}
        </div>
        <div className="workspace-window-actions">
          {headerRight}
          <button type="button" onClick={() => setMaximized(!maximized)}
            aria-label={maximized ? 'Restore window size' : 'Maximize window'}>
            {maximized ? <Minimize2 size={16} /> : <Maximize2 size={16} />}
          </button>
          <button type="button" onClick={onClose} aria-label={`Close ${title} window`} autoFocus>
            <X size={18} />
          </button>
        </div>
      </header>
      <div className="workspace-window-body">{children}</div>
      <footer><kbd>Esc</kbd> <kbd>B</kbd> Close</footer>
    </dialog>
  );
}
