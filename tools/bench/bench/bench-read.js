import http from 'k6/http';
import { check } from 'k6';
import { Rate, Trend } from 'k6/metrics';

const baseUrl = __ENV.BASE_URL;
const token = __ENV.TOKEN;
const taskId = __ENV.TASK_ID || '';
const vus = Number(__ENV.VUS || 100);
const duration = __ENV.DURATION || '30m';

const readDuration = new Trend('read_duration', true);
const requestErrors = new Rate('request_errors');

export const options = {
  scenarios: {
    read: {
      executor: 'constant-vus',
      vus,
      duration,
      exec: 'read',
    },
  },
  thresholds: {
    'read_duration': ['p(95)<=50', 'p(99)<=120'],
    'http_req_failed': ['rate<0.001'],
    'request_errors': ['rate<0.001'],
  },
};

export function setup() {
  if (!baseUrl || !token) {
    throw new Error('BASE_URL and TOKEN are required to run the read benchmark');
  }
  return { baseUrl, token, taskId };
}

export function read(data) {
  const path = data.taskId ? `/api/v1/tasks/${data.taskId}` : '/api/v1/tasks';
  const started = Date.now();
  const response = http.get(`${data.baseUrl}${path}`, {
    headers: { Authorization: `Bearer ${data.token}`, Accept: 'application/json' },
    tags: { endpoint: 'read' },
  });
  readDuration.add(Date.now() - started);
  const ok = check(response, {
    'read status is 200': (res) => res.status === 200,
  });
  requestErrors.add(!ok);
}

export default function () {
  read({ baseUrl, token, taskId });
}
