FROM node:24-alpine AS builder


WORKDIR /app
RUN npm install -g corepack --force && corepack enable && corepack prepare yarn@4.18.1 --activate


COPY package.json yarn.lock .yarnrc.yml ./
RUN yarn install --immutable


COPY index.html tsconfig*.json vite.config.ts ./
COPY public ./public
COPY src ./src
RUN yarn build


FROM nginx:stable-alpine
COPY nginx.conf /etc/nginx/conf.d/default.conf
COPY --from=builder /app/dist /usr/share/nginx/html


EXPOSE 80
