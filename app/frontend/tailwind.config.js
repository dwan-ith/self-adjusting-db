/** @type {import('tailwindcss').Config} */
export default {
  content: ['./index.html', './src/**/*.{js,jsx,ts,tsx}'],
  theme: {
    extend: {
      colors: {
        paper: '#F8F6F1',
        surface: '#FFFFFF',
        subtle: '#F1EDE4',
        ink: '#1C2530',
        muted: '#5A626D',
        eyebrow: '#7D8287',
        accent: '#9A432E',
        accentLight: '#F6EAE6',
        rule: '#DFDAD0',
        sage: '#2F6B4F',
        sageLight: '#EBF4EE',
        ochre: '#A6631B',
        ochreLight: '#F9F0E3',
        navyLight: '#EBF0F5',
      },
      fontFamily: {
        serif: ['"Playfair Display"', 'Georgia', 'Cambria', 'serif'],
        sans: ['Inter', 'system-ui', '-apple-system', 'sans-serif'],
        mono: ['"IBM Plex Mono"', 'Consolas', 'monospace'],
      },
      keyframes: {
        hitPulse: {
          '0%': { boxShadow: '0 0 0 0 rgba(47, 107, 79, 0.55)', borderColor: '#2F6B4F' },
          '70%': { boxShadow: '0 0 0 8px rgba(47, 107, 79, 0)', borderColor: '#2F6B4F' },
          '100%': { boxShadow: '0 0 0 0 rgba(47, 107, 79, 0)' },
        },
        evictFlash: {
          '0%': { boxShadow: '0 0 0 0 rgba(154, 67, 46, 0.65)', borderColor: '#9A432E' },
          '100%': { boxShadow: '0 0 0 8px rgba(154, 67, 46, 0)' },
        },
        loadPop: {
          '0%': { transform: 'scale(0.95)', opacity: '0.65' },
          '100%': { transform: 'scale(1)', opacity: '1' },
        },
      },
      animation: {
        'hit-pulse': 'hitPulse 0.65s ease-out',
        'evict-flash': 'evictFlash 0.65s ease-out',
        'load-pop': 'loadPop 0.35s ease-out',
      },
    },
  },
  plugins: [],
}
