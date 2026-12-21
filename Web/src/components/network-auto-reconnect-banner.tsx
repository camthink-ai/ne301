import { useLingui } from '@lingui/react';
import { Button } from '@/components/ui/button';

type Props = {
  active: boolean;
  onCancel?: () => void | Promise<void>;
  cancelling?: boolean;
};

/**
 * Thin status strip for background auto-reconnect. Not a card — one line of
 * status plus an optional cancel so the user can take over and connect manually.
 */
export default function NetworkAutoReconnectBanner({ active, onCancel, cancelling }: Props) {
  const { i18n } = useLingui();
  if (!active) return null;

  return (
    <div className="mb-4 flex items-center justify-between gap-3 rounded-md border border-amber-200 bg-amber-50 px-3 py-2">
      <p className="text-sm text-amber-800">
        {i18n._('sys.system_management.auto_reconnecting')}
      </p>
      {onCancel && (
        <Button
          type="button"
          size="sm"
          variant="outline"
          disabled={cancelling}
          onClick={() => { onCancel()?.catch(() => undefined); }}
          className="shrink-0"
        >
          {cancelling
            ? i18n._('sys.system_management.auto_reconnect_cancelling')
            : i18n._('sys.system_management.auto_reconnect_cancel')}
        </Button>
      )}
    </div>
  );
}
