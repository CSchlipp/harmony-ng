import { render, screen, waitFor } from '@testing-library/svelte';
import userEvent from '@testing-library/user-event';
import { afterEach, describe, expect, it, vi } from 'vitest';
import { appSnackbar } from '../../../lib/components/snackbar.svelte.js';
import { runningPlugin } from '../../../test/fixtures/plugins';
import { mockHubHttp } from '../../../test/mock-hub-http';
import PluginCard from './PluginCard.svelte';

afterEach(() => appSnackbar().clear());

describe('PluginCard', () => {
  it('is usable again when reading the list back fails after an action', async () => {
    const http = mockHubHttp(
      async () => ({}),
      async () => ({ ok: true }),
    );
    const onchanged = vi.fn(async () => {
      throw new Error('list unreadable');
    });
    render(PluginCard, { http, plugin: runningPlugin, canInstall: true, onchanged });

    await userEvent.click(screen.getByRole('button', { name: 'Restart Demo TV' }));

    await waitFor(() => expect(onchanged).toHaveBeenCalled());
    await waitFor(() =>
      expect(screen.getByRole('button', { name: 'Restart Demo TV' })).toBeEnabled(),
    );
  });

  it('shows the documentation link when the manifest has an http(s) homepage', () => {
    const http = mockHubHttp(
      async () => ({}),
      async () => ({ ok: true }),
    );
    render(PluginCard, {
      http,
      plugin: {
        ...runningPlugin,
        manifest: { ...runningPlugin.manifest, homepage: 'https://example.com/plugins/demo-tv' },
      },
      canInstall: true,
      onchanged: vi.fn(async () => undefined),
    });

    const link = screen.getByRole('link', { name: 'Documentation' });
    expect(link).toHaveAttribute('href', 'https://example.com/plugins/demo-tv');
    expect(link).toHaveAttribute('target', '_blank');
    expect(link).toHaveAttribute('rel', 'noopener noreferrer');
  });

  it('hides the documentation link when homepage is not http(s)', () => {
    const http = mockHubHttp(
      async () => ({}),
      async () => ({ ok: true }),
    );
    render(PluginCard, {
      http,
      plugin: {
        ...runningPlugin,
        manifest: { ...runningPlugin.manifest, homepage: 'javascript:alert(1)' },
      },
      canInstall: true,
      onchanged: vi.fn(async () => undefined),
    });

    expect(screen.queryByRole('link', { name: 'Documentation' })).not.toBeInTheDocument();
  });
});
